// Copyright (c) 2026 Alexander Penkin. MIT License.

#include "PinWrightRpcLibrary.h"

#include "Dispatch/RpcDispatcher.h"
#include "Handlers/ErrorCodes.h"
#include "PinWrightRuntimeSubsystem.h"
#include "Policies/CondensedJsonPrintPolicy.h"
#include "Serialization/JsonReader.h"
#include "Serialization/JsonSerializer.h"
#include "Serialization/JsonWriter.h"
#include "State/JobRegistry.h"
#include "State/PluginState.h"

namespace
{
    FString ToJsonText(const TSharedRef<FJsonObject>& Object)
    {
        FString Text;
        const TSharedRef<TJsonWriter<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>> Writer =
            TJsonWriterFactory<TCHAR, TCondensedJsonPrintPolicy<TCHAR>>::Create(&Text);
        FJsonSerializer::Serialize(Object, Writer);
        return Text;
    }

    FString ErrorText(const FString& Code, const FString& Message,
                      const TSharedPtr<FJsonObject>& Result = nullptr)
    {
        const TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
        Out->SetBoolField(TEXT("success"), false);
        Out->SetStringField(TEXT("error"), Message);
        Out->SetStringField(TEXT("code"), Code);
        if (Result.IsValid())
        {
            Out->SetObjectField(TEXT("result"), Result);
        }
        return ToJsonText(Out);
    }

    FString PendingText(const FString& Method, const FString& Ticket,
                        const TSharedPtr<FJsonObject>& Result = nullptr)
    {
        const TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
        Out->SetBoolField(TEXT("success"), true);
        Out->SetBoolField(TEXT("pending"), true);
        Out->SetStringField(TEXT("ticket"), Ticket);
        Out->SetStringField(TEXT("method"), Method);
        if (Result.IsValid())
        {
            Out->SetObjectField(TEXT("result"), Result);
        }
        return ToJsonText(Out);
    }

    // The answer CallInProcess delivers. TicketId is set only when Call returned before the
    // answer arrived; from then on the answer completes that job instead.
    struct FInProcessAnswer
    {
        bool bAnswered = false;
        bool bSuccess = false;
        FString Message;
        FString ErrorCode;
        TSharedPtr<FJsonObject> Result;
        FString TicketId;
    };
}

FString UPinWrightRpcLibrary::Call(const FString& Method, const FString& ParamsJson, const FString& ClientId)
{
    if (!IsInGameThread())
    {
        return ErrorText(ErrorCodes::ERR_INVALID_ARGUMENT,
            TEXT("unreal.PinWrightRpcLibrary.call runs on the game thread only."));
    }

    UPinWrightRuntimeSubsystem* Subsystem = UPinWrightRuntimeSubsystem::Get();
    if (!Subsystem || !Subsystem->GetDispatcher().IsValid())
    {
        return ErrorText(ErrorCodes::ERR_INTERNAL_ERROR,
            TEXT("PinWright's dispatcher is not running in this process."));
    }

    TSharedPtr<FJsonObject> Params = MakeShared<FJsonObject>();
    if (!ParamsJson.TrimStartAndEnd().IsEmpty())
    {
        const TSharedRef<TJsonReader<TCHAR>> Reader = TJsonReaderFactory<TCHAR>::Create(ParamsJson);
        if (!FJsonSerializer::Deserialize(Reader, Params) || !Params.IsValid())
        {
            return ErrorText(ErrorCodes::ERR_INVALID_JSON,
                FString::Printf(TEXT("Params for '%s' are not a JSON object: %s"),
                    *Method, *Reader->GetErrorMessage()));
        }
    }

    const TSharedRef<FInProcessAnswer> Answer = MakeShared<FInProcessAnswer>();
    const FDateTime CallStart = FDateTime::UtcNow();
    Subsystem->CallInProcess(Method, Params, ClientId,
        [Answer](bool bSuccess, const FString& Message, const TSharedPtr<FJsonObject>& Result,
                 const FString& ErrorCode)
        {
            if (Answer->TicketId.IsEmpty())
            {
                Answer->bAnswered = true;
                Answer->bSuccess = bSuccess;
                Answer->Message = Message;
                Answer->ErrorCode = ErrorCode;
                Answer->Result = Result;
                return;
            }

            // A late answer: the caller holds a ticket, so system.job_status reports it. The
            // message rides in the result because a ticket's error field holds the code.
            const TSharedPtr<FJsonObject> JobResult = MakeShared<FJsonObject>();
            if (Result.IsValid())
            {
                JobResult->Values = Result->Values;
            }
            if (!bSuccess && !Message.IsEmpty())
            {
                JobResult->SetStringField(TEXT("message"), Message);
            }
            FPluginState::Get().GetJobRegistry().Complete(
                Answer->TicketId, bSuccess, JobResult, bSuccess ? FString() : ErrorCode);
        });

    if (!Answer->bAnswered)
    {
        Answer->TicketId = FPluginState::Get().GetJobRegistry().Start(Method, Params.ToSharedRef());
        return PendingText(Method, Answer->TicketId);
    }

    if (!Answer->bSuccess)
    {
        return ErrorText(Answer->ErrorCode, Answer->Message, Answer->Result);
    }

    // A job verb answered with its running ticket (FHandlerContext::StartJob): pending too.
    // Only a ticket this call started: system.job_status on a running job has the same shape.
    FString Status;
    FString JobTicket;
    FJobTicket Ticket;
    if (Answer->Result.IsValid() &&
        Answer->Result->TryGetStringField(TEXT("status"), Status) && Status == TEXT("running") &&
        Answer->Result->TryGetStringField(TEXT("ticket_id"), JobTicket) && !JobTicket.IsEmpty() &&
        FPluginState::Get().GetJobRegistry().Get(JobTicket, Ticket) && Ticket.StartedAt >= CallStart)
    {
        return PendingText(Method, JobTicket, Answer->Result);
    }

    const TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
    Out->SetBoolField(TEXT("success"), true);
    Out->SetObjectField(TEXT("result"),
        Answer->Result.IsValid() ? Answer->Result : MakeShared<FJsonObject>());
    return ToJsonText(Out);
}

FString UPinWrightRpcLibrary::ListMethods()
{
    TArray<TSharedPtr<FJsonValue>> Methods;
    UPinWrightRuntimeSubsystem* Subsystem = UPinWrightRuntimeSubsystem::Get();
    if (Subsystem && Subsystem->GetDispatcher().IsValid())
    {
        TArray<const FHandlerRegistration*> Registrations;
        for (const TPair<FString, FHandlerRegistration>& Entry :
             Subsystem->GetDispatcher()->GetAutoRegisteredHandlers())
        {
            Registrations.Add(&Entry.Value);
        }
        Registrations.Sort([](const FHandlerRegistration& A, const FHandlerRegistration& B)
        {
            return A.MethodName < B.MethodName;
        });

        for (const FHandlerRegistration* Reg : Registrations)
        {
            TArray<TSharedPtr<FJsonValue>> Params;
            for (const FParamSpec& Spec : Reg->Params)
            {
                const TSharedRef<FJsonObject> Param = MakeShared<FJsonObject>();
                Param->SetStringField(TEXT("name"), Spec.Name);
                Param->SetStringField(TEXT("type"), Spec.Type);
                Param->SetStringField(TEXT("description"), Spec.Description);
                Param->SetBoolField(TEXT("required"), Spec.bRequired);
                if (!Spec.Default.IsEmpty())
                {
                    Param->SetStringField(TEXT("default"), Spec.Default);
                }
                TArray<TSharedPtr<FJsonValue>> Aliases;
                for (const FString& Alias : Spec.Aliases)
                {
                    Aliases.Add(MakeShared<FJsonValueString>(Alias));
                }
                for (const FParamAliasSpec& Alias : Spec.TypedAliases)
                {
                    Aliases.Add(MakeShared<FJsonValueString>(Alias.Name));
                }
                if (Aliases.Num() > 0)
                {
                    Param->SetArrayField(TEXT("aliases"), Aliases);
                }
                Params.Add(MakeShared<FJsonValueObject>(Param));
            }

            const TSharedRef<FJsonObject> Method = MakeShared<FJsonObject>();
            Method->SetStringField(TEXT("name"), Reg->MethodName);
            Method->SetStringField(TEXT("category"), Reg->Category);
            Method->SetStringField(TEXT("summary"), Reg->Summary);
            Method->SetBoolField(TEXT("mutating"), Reg->bMutating);
            Method->SetBoolField(TEXT("readOnly"), Reg->bReadOnly);
            Method->SetArrayField(TEXT("params"), Params);
            Methods.Add(MakeShared<FJsonValueObject>(Method));
        }
    }

    const TSharedRef<FJsonObject> Out = MakeShared<FJsonObject>();
    Out->SetArrayField(TEXT("methods"), Methods);
    return ToJsonText(Out);
}

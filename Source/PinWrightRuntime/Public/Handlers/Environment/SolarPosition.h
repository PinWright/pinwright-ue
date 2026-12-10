// Copyright (c) 2026 Alexander Penkin. MIT License.

// Sun direction for environment.control.set_sun_position: NOAA solar position and the mapping
// from compass angles to a directional light's rotation. Header-only and pure, so the editor
// module's tests check it without a world.
//
// CONVENTIONS.
//   * azimuth: compass bearing of the sun, degrees clockwise from geographic north (90 = east).
//   * elevation: degrees above the horizon (negative = below it).
//   * northYaw: the UE world yaw that points to geographic north. 0 means north is +X; UE yaw
//     turns +X towards +Y (clockwise seen from above, Z up), so east is then +Y.
//   * light-travel yaw / pitch: the directional light's own rotation. A directional light shines
//     along its forward (+X) axis, from the sun towards the ground, so its yaw is the sun's world
//     yaw + 180 and its pitch is -elevation.
#pragma once

#include "CoreMinimal.h"
#include "Misc/DateTime.h"

namespace PinWrightSolar
{

struct FSunAngles
{
    double AzimuthDeg = 0.0;
    double ElevationDeg = 0.0;
};

// NOAA Global Monitoring Laboratory, "General Solar Position Calculations": fractional year,
// equation of time, declination, true solar time, hour angle, then zenith and azimuth. Geometric
// position (no atmospheric refraction, which lifts the apparent sun by up to ~0.6 degrees at the
// horizon); the formulas are accurate to well under a degree. Latitude north-positive, longitude
// east-positive, degrees.
inline FSunAngles SolarPosition(const FDateTime& Utc, double LatitudeDeg, double LongitudeDeg)
{
    const double DaysInYear = FDateTime::IsLeapYear(Utc.GetYear()) ? 366.0 : 365.0;
    const double Hours = Utc.GetHour() + Utc.GetMinute() / 60.0
        + (Utc.GetSecond() + Utc.GetMillisecond() / 1000.0) / 3600.0;
    const double Gamma = 2.0 * UE_DOUBLE_PI / DaysInYear * (Utc.GetDayOfYear() - 1 + (Hours - 12.0) / 24.0);

    const double EqTimeMinutes = 229.18 * (0.000075 + 0.001868 * FMath::Cos(Gamma)
        - 0.032077 * FMath::Sin(Gamma) - 0.014615 * FMath::Cos(2.0 * Gamma)
        - 0.040849 * FMath::Sin(2.0 * Gamma));
    const double Decl = 0.006918 - 0.399912 * FMath::Cos(Gamma) + 0.070257 * FMath::Sin(Gamma)
        - 0.006758 * FMath::Cos(2.0 * Gamma) + 0.000907 * FMath::Sin(2.0 * Gamma)
        - 0.002697 * FMath::Cos(3.0 * Gamma) + 0.00148 * FMath::Sin(3.0 * Gamma);

    const double TrueSolarMinutes = Hours * 60.0 + EqTimeMinutes + 4.0 * LongitudeDeg;
    const double HourAngle = FMath::DegreesToRadians(TrueSolarMinutes / 4.0 - 180.0);
    const double Lat = FMath::DegreesToRadians(LatitudeDeg);

    const double CosZenith = FMath::Clamp(FMath::Sin(Lat) * FMath::Sin(Decl)
        + FMath::Cos(Lat) * FMath::Cos(Decl) * FMath::Cos(HourAngle), -1.0, 1.0);
    // atan2 form of NOAA's azimuth: quadrant-correct for morning and afternoon without the
    // hour-angle sign branch, measured clockwise from north.
    const double Azimuth = FMath::RadiansToDegrees(FMath::Atan2(-FMath::Sin(HourAngle),
        FMath::Tan(Decl) * FMath::Cos(Lat) - FMath::Sin(Lat) * FMath::Cos(HourAngle)));

    FSunAngles Out;
    Out.AzimuthDeg = FMath::Fmod(Azimuth + 360.0, 360.0);
    Out.ElevationDeg = 90.0 - FMath::RadiansToDegrees(FMath::Acos(CosZenith));
    return Out;
}

// The directional light rotation that shines from the sun at these angles.
inline FRotator LightRotation(const FSunAngles& Sun, double NorthYawDeg)
{
    return FRotator(-Sun.ElevationDeg,
        FRotator::NormalizeAxis(NorthYawDeg + Sun.AzimuthDeg + 180.0), 0.0);
}

// Inverse of LightRotation's yaw: the compass azimuth of a sun whose light travels at LightYawDeg.
inline double AzimuthFromLightYaw(double LightYawDeg, double NorthYawDeg)
{
    return FMath::Fmod(FMath::Fmod(LightYawDeg - 180.0 - NorthYawDeg, 360.0) + 360.0, 360.0);
}

} // namespace PinWrightSolar

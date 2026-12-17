#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace ppa
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kHalfPi = 1.57079632679489661923f;
constexpr float kEpsilon = 1.0e-6f;
constexpr float kFloatEps = 1.0e-7f;

inline float Clamp(float value, float minVal, float maxVal)
{
    return std::max(minVal, std::min(value, maxVal));
}

inline float Lerp(float a, float b, float t)
{
    return a + (b - a) * t;
}

inline float Sign(float v)
{
    return v >= 0.0f ? 1.0f : -1.0f;
}

inline float SelectNonNeg(float cmp, float ifGeZero, float ifLtZero)
{
    return cmp >= 0.0f ? ifGeZero : ifLtZero;
}

inline float SafeSqrt(float v)
{
    return v > 0.0f ? std::sqrt(v) : 0.0f;
}

inline float SafeAsin(float v)
{
    return std::asin(Clamp(v, -1.0f, 1.0f));
}

inline float SafeAcos(float v)
{
    return std::acos(Clamp(v, -1.0f, 1.0f));
}

inline float DegToRad(float deg)
{
    return deg * (kPi / 180.0f);
}

inline float RadToDeg(float rad)
{
    return rad * (180.0f / kPi);
}

struct Vec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;

    constexpr Vec3() = default;
    constexpr Vec3(float ix, float iy, float iz) : x(ix), y(iy), z(iz) {}

    Vec3 operator+(const Vec3& r) const { return {x + r.x, y + r.y, z + r.z}; }
    Vec3 operator-(const Vec3& r) const { return {x - r.x, y - r.y, z - r.z}; }
    Vec3 operator-() const { return {-x, -y, -z}; }
    Vec3 operator*(float s) const { return {x * s, y * s, z * s}; }
    Vec3 operator/(float s) const { const float inv = 1.0f / s; return {x * inv, y * inv, z * inv}; }

    Vec3& operator+=(const Vec3& r) { x += r.x; y += r.y; z += r.z; return *this; }
    Vec3& operator-=(const Vec3& r) { x -= r.x; y -= r.y; z -= r.z; return *this; }
    Vec3& operator*=(float s) { x *= s; y *= s; z *= s; return *this; }
    Vec3& operator/=(float s) { const float inv = 1.0f / s; x *= inv; y *= inv; z *= inv; return *this; }

    float Dot(const Vec3& r) const { return x * r.x + y * r.y + z * r.z; }
    Vec3 Cross(const Vec3& r) const
    {
        return {
            y * r.z - z * r.y,
            z * r.x - x * r.z,
            x * r.y - y * r.x
        };
    }

    float LengthSq() const { return x * x + y * y + z * z; }
    float Length() const { return std::sqrt(LengthSq()); }
    float Distance(const Vec3& other) const { return (*this - other).Length(); }
    float DistanceSq(const Vec3& other) const { return (*this - other).LengthSq(); }

    void NormalizeInPlace()
    {
        const float lenSq = LengthSq();
        if (lenSq > 1.0e-20f)
        {
            const float inv = 1.0f / std::sqrt(lenSq);
            x *= inv;
            y *= inv;
            z *= inv;
        }
    }

    Vec3 Normalized(const Vec3& fallback = {0.0f, 0.0f, 1.0f}) const
    {
        const float lenSq = LengthSq();
        if (lenSq <= kEpsilon * kEpsilon)
            return fallback;
        const float inv = 1.0f / std::sqrt(lenSq);
        return {x * inv, y * inv, z * inv};
    }

    Vec3 ClampedLength(float maxLen) const
    {
        const float lenSq = LengthSq();
        if (lenSq > maxLen * maxLen && lenSq > kEpsilon * kEpsilon)
        {
            const float scale = maxLen / std::sqrt(lenSq);
            return {x * scale, y * scale, z * scale};
        }
        return *this;
    }

    bool IsFinite() const
    {
        return std::isfinite(x) && std::isfinite(y) && std::isfinite(z);
    }

    bool IsNearZero(float eps = 1.0e-7f) const
    {
        return LengthSq() <= eps * eps;
    }

    static Vec3 Zero() { return {0.0f, 0.0f, 0.0f}; }
    static Vec3 UnitX() { return {1.0f, 0.0f, 0.0f}; }
    static Vec3 UnitY() { return {0.0f, 1.0f, 0.0f}; }
    static Vec3 UnitZ() { return {0.0f, 0.0f, 1.0f}; }
    static Vec3 Lerp(const Vec3& a, const Vec3& b, float t) { return a + (b - a) * t; }
};

inline Vec3 operator*(float s, const Vec3& v) { return v * s; }

struct Mat34;

struct Quat
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;

    constexpr Quat() = default;
    constexpr Quat(float ix, float iy, float iz, float iw) : x(ix), y(iy), z(iz), w(iw) {}

    static Quat Identity() { return {0.0f, 0.0f, 0.0f, 1.0f}; }
    static Quat FromAxisAngle(const Vec3& axis, float radians);
    static Quat FromRotationVector(const Vec3& rotVec);
    static Quat FromEulerXYZ(float rx, float ry, float rz);
    static Quat FromVectors(const Vec3& from, const Vec3& to);
    static Quat FromVectorsAroundAxis(const Vec3& from, const Vec3& to, const Vec3& axis);

    Quat Conjugate() const { return {-x, -y, -z, w}; }
    float Dot(const Quat& r) const { return x * r.x + y * r.y + z * r.z + w * r.w; }
    float LengthSq() const { return x * x + y * y + z * z + w * w; }
    Quat Normalized() const;

    Quat operator*(const Quat& r) const;
    Vec3 Rotate(const Vec3& v) const;
    Vec3 Unrotate(const Vec3& v) const;
    Vec3 ToRotationVector() const;
    void ToAxisAngle(Vec3& outAxis, float& outAngle) const;

    static Quat Slerp(const Quat& a, const Quat& b, float t);
};

// Rigid transform with explicit orthonormal basis vectors:
//   right   (basis axis 0 / local +X)
//   forward (basis axis 1 / local +Y)
//   up      (basis axis 2 / local +Z)
//   pos     (translation)
//
// TransformPoint(v)        = pos + right * v.x + forward * v.y + up * v.z
// InverseTransformPoint(v) = { (v - pos).Dot(right), (v - pos).Dot(forward), (v - pos).Dot(up) }
struct Mat34
{
    Vec3 right{1.0f, 0.0f, 0.0f};
    Vec3 forward{0.0f, 1.0f, 0.0f};
    Vec3 up{0.0f, 0.0f, 1.0f};
    Vec3 pos{0.0f, 0.0f, 0.0f};

    static Mat34 Identity() { return {}; }
    static Mat34 FromQuatPos(const Quat& q, const Vec3& p);
    static Mat34 FromBasisPos(const Vec3& r, const Vec3& f, const Vec3& u, const Vec3& p);
    static Mat34 FromEulerXYZ(float rx, float ry, float rz, const Vec3& p = Vec3::Zero());
    static Mat34 FromAxisAngle(const Vec3& unitAxis, float radians);

    Vec3 TransformPoint(const Vec3& localPt) const
    {
        return pos + right * localPt.x + forward * localPt.y + up * localPt.z;
    }

    Vec3 TransformVector(const Vec3& localVec) const
    {
        return right * localVec.x + forward * localVec.y + up * localVec.z;
    }

    Vec3 InverseTransformVector(const Vec3& worldVec) const
    {
        return {
            worldVec.Dot(right),
            worldVec.Dot(forward),
            worldVec.Dot(up)
        };
    }

    Vec3 InverseTransformPoint(const Vec3& worldPt) const
    {
        return InverseTransformVector(worldPt - pos);
    }

    Mat34 FastInverse() const;
    Mat34 Transposed3x3() const;

    // Column-composition: (*this) * rhs (applies rhs first, then *this).
    Mat34 Multiply(const Mat34& rhs) const;

    // Row-composition: applies *this first, then outer (equivalent to outer.Multiply(*this)).
    Mat34 ComposeAfter(const Mat34& outer) const;
    Mat34 Compose3x3After(const Mat34& outer) const;

    // Expresses *this in the coordinate frame of 'frame': frame^-1 * (*this).
    Mat34 ExpressInFrame(const Mat34& frame) const;
    Mat34 ExpressRotationInFrame(const Mat34& frame) const;

    Quat ToQuat() const;
};

// 3-DOF joint angular parameterization:
//   lean1: primary flexion/extension swing
//   lean2: secondary lateral abduction/adduction swing
//   twist: axial twist rotation
struct SwingTwistAngles
{
    float lean1 = 0.0f;
    float lean2 = 0.0f;
    float twist = 0.0f;
};

// Standard X-axis Swing-Twist decomposition & reconstruction (used by generic adapters).
SwingTwistAngles DecomposeSwingTwist(const Quat& q);
Quat ComposeSwingTwist(const SwingTwistAngles& angles);

// Joint-drive Swing-Twist conversion (Z-axis twist, X/Y swing):
//   Vec3 component layout: x = twist, y = lean1, z = lean2.
Vec3 QuatToDriveTwistSwing(const Quat& q);
Quat DriveTwistSwingToQuat(const Vec3& twistLean);

// Independent-twist limit-space conversion (Z-axis twist, X/Y swing):
//   Vec3 component layout: x = twist, y = lean1, z = lean2.
Vec3 QuatToLimitTwistSwing(const Quat& q);
Quat LimitTwistSwingToQuat(const Vec3& twistLean);

// Clamps (a, b) radially inside ellipse (a / radA)^2 + (b / radB)^2 <= maxRadius^2.
// Returns true if clamping occurred.
bool ClampToEllipse(float& a, float& b, float radA, float radB, float maxRadius = 1.0f);

// Exact Newton-iteration projection of (x, y) onto the closest point on ellipse (x/A)^2 + (y/B)^2 = 1.
void ClosestPointOnEllipse(float& x, float& y, float semiAxisA, float semiAxisB);

// Projects vector onto the horizontal plane orthogonal to upAxis, optionally setting height along upAxis.
Vec3 LevelVector(const Vec3& v, const Vec3& upAxis, float heightAlongUp = 0.0f);
float HorizontalDistance(const Vec3& a, const Vec3& b, const Vec3& upAxis);

// Computes an arbitrary unit vector orthogonal to u.
Vec3 GetOrthogonalUnitVector(const Vec3& u);

// Enforces minimum distance between two foot target positions.
void SeparateFootTargets(Vec3& leftFoot, Vec3& rightFoot, float minDistance);

// Constrains maximum distance between two foot targets by pulling them toward balancePoint.
void ConstrainFootTargets(Vec3& leftFoot, Vec3& rightFoot, float maxDistance, Vec3 balancePoint);

// Computes desired hip turn angle from horizontal velocity and pelvis orientation.
float ComputeVelocityTurnAngle(
    float dirSign,
    const Mat34& pelvisFrame,
    const Vec3& velocity,
    const Vec3& comAngVel,
    bool dualFacing,
    bool incremental);

// Clamps a world-space foot target to the elliptical hip-reach envelope centered beneath the pelvis.
void ClampFootTargetToPelvisReach(
    Vec3& target,
    const Vec3& upAxis,
    const Mat34& pelvisFrame,
    float lean1Extent,
    float lean2Extent);

// Fast 4-edge foot support rectangle insideness test (positive = inside, negative = outside).
float EvaluateFootRectSupport(
    const Vec3& queryPoint,
    const Mat34* leftFoot,
    const Mat34* rightFoot,
    float footHalfWidth,
    float footHalfLength,
    const Vec3& upAxis,
    Vec3* outNearestPoint = nullptr);

// Evaluates signed distance from a point to the convex foot/hand support region projected onto horizontal plane.
// Returns <= 0 when inside support, > 0 when outside (distance outside in meters).
// Outputs closest point on support boundary (Zero Moment Point projection) if outClosestPoint != nullptr.
float EvaluateSupportPolygon(
    const Vec3& queryPoint,
    const Mat34* leftFoot,
    const Mat34* rightFoot,
    const Mat34* leftHand,
    bool leftHandGrounded,
    const Mat34* rightHand,
    bool rightHandGrounded,
    float footHalfWidth,
    float footHalfLength,
    const Vec3& upAxis,
    Vec3* outClosestPoint = nullptr);

// Clips a step target segment (fromPosition -> position) against a 2D clockwise obstacle polygon.
void ClipSegmentToConvexPolygon2D(
    const Vec3* polygonCorners,
    int cornerCount,
    const Vec3& position,
    const Vec3& fromPosition,
    Vec3* outPoint);

} // namespace ppa

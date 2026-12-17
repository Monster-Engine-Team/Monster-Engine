#include "ppa/MathTypes.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <vector>

namespace ppa
{

Quat Quat::FromAxisAngle(const Vec3& axis, float radians)
{
    const Vec3 n = axis.Normalized({1.0f, 0.0f, 0.0f});
    const float half = 0.5f * radians;
    const float s = std::sin(half);
    return {n.x * s, n.y * s, n.z * s, std::cos(half)};
}

Quat Quat::FromRotationVector(const Vec3& rotVec)
{
    const float angle = rotVec.Length();
    if (angle <= kEpsilon)
    {
        return Quat(0.5f * rotVec.x, 0.5f * rotVec.y, 0.5f * rotVec.z, 1.0f).Normalized();
    }
    const float half = 0.5f * angle;
    const float s = std::sin(half) / angle;
    return {rotVec.x * s, rotVec.y * s, rotVec.z * s, std::cos(half)};
}

Quat Quat::FromEulerXYZ(float rx, float ry, float rz)
{
    const Quat qx = FromAxisAngle({1.0f, 0.0f, 0.0f}, rx);
    const Quat qy = FromAxisAngle({0.0f, 1.0f, 0.0f}, ry);
    const Quat qz = FromAxisAngle({0.0f, 0.0f, 1.0f}, rz);
    return (qz * qy * qx).Normalized();
}

Quat Quat::FromVectors(const Vec3& from, const Vec3& to)
{
    const Vec3 fromN = from.Normalized({0.0f, 0.0f, 1.0f});
    Vec3 toN = to.Normalized({0.0f, 0.0f, 1.0f});
    const float dot = fromN.Dot(toN);

    if (std::fabs(dot - 1.0f) < kEpsilon)
    {
        return Identity();
    }

    if (std::fabs(dot + 1.0f) < kEpsilon)
    {
        const float ax = std::fabs(fromN.x);
        const float ay = std::fabs(fromN.y);
        const float az = std::fabs(fromN.z);
        if (az >= ax && az >= ay)
        {
            toN = {0.0f, 1.0f, 0.0f};
        }
        else
        {
            toN = {0.0f, 0.0f, 1.0f};
        }
        const Vec3 axis = fromN.Cross(toN).Normalized({1.0f, 0.0f, 0.0f});
        return {axis.x, axis.y, axis.z, 0.0f};
    }

    const Vec3 c = fromN.Cross(toN);
    return Quat(c.x, c.y, c.z, dot + 1.0f).Normalized();
}

Quat Quat::FromVectorsAroundAxis(const Vec3& from, const Vec3& to, const Vec3& axis)
{
    const Vec3 unitAxis = axis.Normalized({0.0f, 0.0f, 1.0f});
    const Vec3 fromProj = (from - unitAxis * from.Dot(unitAxis)).Normalized({1.0f, 0.0f, 0.0f});
    const Vec3 toProj = (to - unitAxis * to.Dot(unitAxis)).Normalized({1.0f, 0.0f, 0.0f});
    const float dot = Clamp(fromProj.Dot(toProj), -1.0f, 1.0f);

    if (std::fabs(dot - 1.0f) < kEpsilon)
        return Identity();
    if (std::fabs(dot + 1.0f) < kEpsilon)
        return FromAxisAngle(unitAxis, kPi);

    const Vec3 cross = fromProj.Cross(toProj);
    const float angle = SafeAcos(dot);
    return FromAxisAngle(cross.Dot(unitAxis) >= 0.0f ? unitAxis : -unitAxis, angle);
}

Quat Quat::Normalized() const
{
    const float lenSq = LengthSq();
    if (lenSq <= 1.0e-20f)
        return Identity();
    const float inv = 1.0f / std::sqrt(lenSq);
    return {x * inv, y * inv, z * inv, w * inv};
}

Quat Quat::operator*(const Quat& r) const
{
    return {
        w * r.x + x * r.w + y * r.z - z * r.y,
        w * r.y - x * r.z + y * r.w + z * r.x,
        w * r.z + x * r.y - y * r.x + z * r.w,
        w * r.w - x * r.x - y * r.y - z * r.z
    };
}

Vec3 Quat::Rotate(const Vec3& v) const
{
    const Vec3 u{x, y, z};
    const Vec3 t = 2.0f * u.Cross(v);
    return v + w * t + u.Cross(t);
}

Vec3 Quat::Unrotate(const Vec3& v) const
{
    const Vec3 u{x, y, z};
    const Vec3 t = 2.0f * u.Cross(v);
    return v - w * t + u.Cross(t);
}

Vec3 Quat::ToRotationVector() const
{
    Quat q = Normalized();
    if (q.w < 0.0f)
    {
        q = {-q.x, -q.y, -q.z, -q.w};
    }
    const Vec3 v{q.x, q.y, q.z};
    const float sinHalf = v.Length();
    if (sinHalf <= kEpsilon)
    {
        return 2.0f * v;
    }
    const float angle = 2.0f * std::atan2(sinHalf, q.w);
    return v * (angle / sinHalf);
}

void Quat::ToAxisAngle(Vec3& outAxis, float& outAngle) const
{
    outAngle = 2.0f * SafeAcos(w);
    const Vec3 v{x, y, z};
    const float lenSq = v.LengthSq();
    if (lenSq > 1.0e-12f)
    {
        const float inv = 1.0f / std::sqrt(lenSq);
        outAxis = {v.x * inv, v.y * inv, v.z * inv};
    }
    else
    {
        outAxis = Vec3::Zero();
    }
}

Quat Quat::Slerp(const Quat& a, const Quat& b, float t)
{
    Quat q1 = a.Normalized();
    Quat q2 = b.Normalized();
    float dot = q1.Dot(q2);
    if (dot < 0.0f)
    {
        dot = -dot;
        q2 = {-q2.x, -q2.y, -q2.z, -q2.w};
    }
    if (dot > 0.9995f)
    {
        return Quat(
            Lerp(q1.x, q2.x, t),
            Lerp(q1.y, q2.y, t),
            Lerp(q1.z, q2.z, t),
            Lerp(q1.w, q2.w, t)
        ).Normalized();
    }
    const float theta0 = SafeAcos(dot);
    const float sinTheta0 = std::sin(theta0);
    const float w1 = std::sin((1.0f - t) * theta0) / sinTheta0;
    const float w2 = std::sin(t * theta0) / sinTheta0;
    return {
        q1.x * w1 + q2.x * w2,
        q1.y * w1 + q2.y * w2,
        q1.z * w1 + q2.z * w2,
        q1.w * w1 + q2.w * w2
    };
}

Mat34 Mat34::FromQuatPos(const Quat& qIn, const Vec3& p)
{
    const Quat q = qIn.Normalized();
    const float xx = q.x * q.x;
    const float yy = q.y * q.y;
    const float zz = q.z * q.z;
    const float xy = q.x * q.y;
    const float xz = q.x * q.z;
    const float yz = q.y * q.z;
    const float wx = q.w * q.x;
    const float wy = q.w * q.y;
    const float wz = q.w * q.z;

    Mat34 m;
    m.right   = {1.0f - 2.0f * (yy + zz), 2.0f * (xy + wz), 2.0f * (xz - wy)};
    m.forward = {2.0f * (xy - wz), 1.0f - 2.0f * (xx + zz), 2.0f * (yz + wx)};
    m.up      = {2.0f * (xz + wy), 2.0f * (yz - wx), 1.0f - 2.0f * (xx + yy)};
    m.pos     = p;
    return m;
}

Mat34 Mat34::FromBasisPos(const Vec3& r, const Vec3& f, const Vec3& u, const Vec3& p)
{
    Mat34 m;
    m.right = r;
    m.forward = f;
    m.up = u;
    m.pos = p;
    return m;
}

Mat34 Mat34::FromEulerXYZ(float rx, float ry, float rz, const Vec3& p)
{
    const float sx = (rx == 0.0f) ? 0.0f : std::sin(rx);
    const float cx = (rx == 0.0f) ? 1.0f : std::cos(rx);
    const float sy = (ry == 0.0f) ? 0.0f : std::sin(ry);
    const float cy = (ry == 0.0f) ? 1.0f : std::cos(ry);
    const float sz = (rz == 0.0f) ? 0.0f : std::sin(rz);
    const float cz = (rz == 0.0f) ? 1.0f : std::cos(rz);

    Mat34 m;
    m.right   = {cy * cz, cy * sz, -sy};
    m.forward = {sx * sy * cz - cx * sz, sx * sy * sz + cx * cz, sx * cy};
    m.up      = {cx * sy * cz + sx * sz, cx * sy * sz - sx * cz, cx * cy};
    m.pos     = p;
    return m;
}

Mat34 Mat34::FromAxisAngle(const Vec3& unitAxis, float radians)
{
    return FromQuatPos(Quat::FromAxisAngle(unitAxis, radians), Vec3::Zero());
}

Mat34 Mat34::FastInverse() const
{
    Mat34 inv;
    inv.right   = {right.x, forward.x, up.x};
    inv.forward = {right.y, forward.y, up.y};
    inv.up      = {right.z, forward.z, up.z};
    inv.pos     = {
        -pos.Dot(right),
        -pos.Dot(forward),
        -pos.Dot(up)
    };
    return inv;
}

Mat34 Mat34::Transposed3x3() const
{
    Mat34 out;
    out.right   = {right.x, forward.x, up.x};
    out.forward = {right.y, forward.y, up.y};
    out.up      = {right.z, forward.z, up.z};
    out.pos     = pos;
    return out;
}

Mat34 Mat34::Multiply(const Mat34& rhs) const
{
    Mat34 out;
    out.right   = TransformVector(rhs.right);
    out.forward = TransformVector(rhs.forward);
    out.up      = TransformVector(rhs.up);
    out.pos     = TransformPoint(rhs.pos);
    return out;
}

Mat34 Mat34::ComposeAfter(const Mat34& outer) const
{
    return outer.Multiply(*this);
}

Mat34 Mat34::Compose3x3After(const Mat34& outer) const
{
    Mat34 out;
    out.right   = outer.TransformVector(right);
    out.forward = outer.TransformVector(forward);
    out.up      = outer.TransformVector(up);
    out.pos     = pos;
    return out;
}

Mat34 Mat34::ExpressInFrame(const Mat34& frame) const
{
    Mat34 out;
    out.right   = frame.InverseTransformVector(right);
    out.forward = frame.InverseTransformVector(forward);
    out.up      = frame.InverseTransformVector(up);
    out.pos     = frame.InverseTransformPoint(pos);
    return out;
}

Mat34 Mat34::ExpressRotationInFrame(const Mat34& frame) const
{
    Mat34 out;
    out.right   = frame.InverseTransformVector(right);
    out.forward = frame.InverseTransformVector(forward);
    out.up      = frame.InverseTransformVector(up);
    out.pos     = pos;
    return out;
}

Quat Mat34::ToQuat() const
{
    const float m00 = right.x, m01 = forward.x, m02 = up.x;
    const float m10 = right.y, m11 = forward.y, m12 = up.y;
    const float m20 = right.z, m21 = forward.z, m22 = up.z;
    const float trace = m00 + m11 + m22;
    Quat q;
    if (trace > 0.0f)
    {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q.w = 0.25f * s;
        q.x = (m21 - m12) / s;
        q.y = (m02 - m20) / s;
        q.z = (m10 - m01) / s;
    }
    else if (m00 > m11 && m00 > m22)
    {
        const float s = std::sqrt(std::max(kEpsilon, 1.0f + m00 - m11 - m22)) * 2.0f;
        q.w = (m21 - m12) / s;
        q.x = 0.25f * s;
        q.y = (m01 + m10) / s;
        q.z = (m02 + m20) / s;
    }
    else if (m11 > m22)
    {
        const float s = std::sqrt(std::max(kEpsilon, 1.0f + m11 - m00 - m22)) * 2.0f;
        q.w = (m02 - m20) / s;
        q.x = (m01 + m10) / s;
        q.y = 0.25f * s;
        q.z = (m12 + m21) / s;
    }
    else
    {
        const float s = std::sqrt(std::max(kEpsilon, 1.0f + m22 - m00 - m11)) * 2.0f;
        q.w = (m10 - m01) / s;
        q.x = (m02 + m20) / s;
        q.y = (m12 + m21) / s;
        q.z = 0.25f * s;
    }
    return q.Normalized();
}

SwingTwistAngles DecomposeSwingTwist(const Quat& qIn)
{
    Quat q = qIn.Normalized();
    if (q.w < 0.0f)
    {
        q = {-q.x, -q.y, -q.z, -q.w};
    }

    Quat qTwist{q.x, 0.0f, 0.0f, q.w};
    const float twistNormSq = qTwist.x * qTwist.x + qTwist.w * qTwist.w;
    if (twistNormSq > kEpsilon * kEpsilon)
    {
        const float inv = 1.0f / std::sqrt(twistNormSq);
        qTwist.x *= inv;
        qTwist.w *= inv;
    }
    else
    {
        qTwist = Quat::Identity();
    }

    Quat qSwing = q * qTwist.Conjugate();
    if (qSwing.w < 0.0f)
    {
        qSwing = {-qSwing.x, -qSwing.y, -qSwing.z, -qSwing.w};
    }

    SwingTwistAngles out;
    out.twist = 2.0f * std::atan2(qTwist.x, qTwist.w);

    const float sinHalf = std::sqrt(qSwing.y * qSwing.y + qSwing.z * qSwing.z);
    if (sinHalf > kEpsilon)
    {
        const float theta = 2.0f * std::atan2(sinHalf, qSwing.w);
        const float scale = theta / sinHalf;
        out.lean2 = qSwing.y * scale;
        out.lean1 = qSwing.z * scale;
    }
    else
    {
        out.lean2 = 2.0f * qSwing.y;
        out.lean1 = 2.0f * qSwing.z;
    }

    return out;
}

Quat ComposeSwingTwist(const SwingTwistAngles& angles)
{
    const Quat qSwing = Quat::FromRotationVector({0.0f, angles.lean2, angles.lean1});
    const Quat qTwist = Quat::FromAxisAngle({1.0f, 0.0f, 0.0f}, angles.twist);
    return (qSwing * qTwist).Normalized();
}

Vec3 QuatToDriveTwistSwing(const Quat& q)
{
    const Vec3 u = q.Rotate({0.0f, 0.0f, 1.0f});
    const float sineTheta = std::sqrt(u.x * u.x + u.y * u.y);

    float lean1 = 0.0f;
    float lean2 = 0.0f;
    float twist = 0.0f;

    if (sineTheta > FLT_EPSILON)
    {
        const float theta = std::atan2(sineTheta, u.z);
        const float invSine = 1.0f / sineTheta;
        const float uXoverS = u.x * invSine;
        const float uYoverS = u.y * invSine;
        const float halfTheta = 0.5f * theta;
        const float sinHalf = std::sin(halfTheta);
        const float cosHalf = std::cos(halfTheta);

        const Quat unLean(sinHalf * uYoverS, -sinHalf * uXoverS, 0.0f, cosHalf);
        const Quat qTwistOnly = unLean * q;

        lean1 = uXoverS * theta;
        lean2 = uYoverS * theta;
        twist = 2.0f * std::atan2(qTwistOnly.z, qTwistOnly.w);
    }
    else
    {
        twist = 2.0f * std::atan2(q.z, q.w);
    }

    // Wrap twist to [-pi, pi]
    twist = SelectNonNeg(twist - kPi, twist - kTwoPi, twist);
    twist = SelectNonNeg(twist + kPi, twist, twist + kTwoPi);

    return {twist, lean1, lean2};
}

Quat DriveTwistSwingToQuat(const Vec3& twistLean)
{
    const float twistAngle = twistLean.x;
    const float lean1Angle = twistLean.y;
    const float lean2Angle = twistLean.z;

    const float halfTwist = 0.5f * twistAngle;
    const Quat qTwist(0.0f, 0.0f, std::sin(halfTwist), std::cos(halfTwist));

    const float leanAngle = std::sqrt(lean1Angle * lean1Angle + lean2Angle * lean2Angle);
    const float halfLean = 0.5f * leanAngle;
    const float sineOverAngle = (halfLean < FLT_EPSILON) ? 1.0f : (std::sin(halfLean) / halfLean);
    const float alpha = 0.5f * sineOverAngle;
    const Quat qLean(-alpha * lean2Angle, alpha * lean1Angle, 0.0f, std::cos(halfLean));

    return qLean * qTwist;
}

Vec3 QuatToLimitTwistSwing(const Quat& quat)
{
    Vec3 result = Vec3::Zero();
    const Quat reordered(quat.z, quat.y, quat.x, quat.w);
    if (SafeSqrt(reordered.x * reordered.x + reordered.y * reordered.y + reordered.z * reordered.z) > 0.0f)
    {
        const float chs2 = reordered.w * reordered.w + reordered.x * reordered.x;
        float tw = 0.0f;
        float s1 = 0.0f;
        float s2 = 0.0f;
        if (chs2 > 1.2e-7f)
        {
            const float chs = SafeSqrt(chs2);
            const float mul = 1.0f / (chs * (chs + 1.0f));
            tw = SelectNonNeg(reordered.w, reordered.x / (reordered.w + chs), reordered.x / (reordered.w - chs));
            s1 = mul * (reordered.x * reordered.y - reordered.w * reordered.z);
            s2 = mul * (reordered.w * reordered.y + reordered.x * reordered.z);
        }
        else
        {
            const float rshs = 1.0f / SafeSqrt(1.0f - chs2);
            s1 = -rshs * reordered.z;
            s2 = rshs * reordered.y;
        }
        const float a = SafeSqrt(s1 * s1 + s2 * s2);
        const float b = 4.0f * std::atan(a);
        if (a > 1.0e-10f)
            result = {4.0f * std::atan(tw), s2 * b / a, s1 * b / a};
    }
    return result;
}

Quat LimitTwistSwingToQuat(const Vec3& ts)
{
    if (ts.Length() <= 0.0f)
        return Quat::Identity();

    const float tw = ts.x;
    const float s1 = ts.y;
    const float s2 = ts.z;
    const float a = SafeSqrt(s1 * s1 + s2 * s2);
    const float bTan = std::tan(a * 0.25f);
    const float invA = 1.0f / (a + kFloatEps);

    const float t0 = std::tan(tw * 0.25f);
    const float t1 = SelectNonNeg(a, s2 * bTan * invA, 0.0f);
    const float t2 = SelectNonNeg(a, s1 * bTan * invA, 0.0f);

    const float b = 2.0f / (1.0f + t1 * t1 + t2 * t2);
    const float c = 2.0f / (1.0f + t0 * t0);

    Quat q;
    q.w = (b - 1.0f) * (c - 1.0f);
    q.z = t0 * (b - 1.0f) * c;
    q.y = b * (c * t0 * t1 + (c - 1.0f) * t2);
    q.x = b * (c * t0 * t2 - (c - 1.0f) * t1);
    return q;
}

bool ClampToEllipse(float& a, float& b, float radA, float radB, float maxRadius)
{
    const float rA = std::max(kEpsilon, radA * maxRadius);
    const float rB = std::max(kEpsilon, radB * maxRadius);
    const float na = a / rA;
    const float nb = b / rB;
    const float rSq = na * na + nb * nb;
    if (rSq > 1.0f)
    {
        const float invR = 1.0f / std::sqrt(rSq);
        a = na * invR * rA;
        b = nb * invR * rB;
        return true;
    }
    return false;
}

void ClosestPointOnEllipse(float& x, float& y, float semiAxisA, float semiAxisB)
{
    const float A = std::max(kEpsilon, semiAxisA);
    const float B = std::max(kEpsilon, semiAxisB);
    constexpr unsigned int kMaxIterations = 100;

    float xSwitch = 1.0f;
    if (x < 0.0f)
    {
        xSwitch = -1.0f;
        x = -x;
    }
    float ySwitch = 1.0f;
    if (y < 0.0f)
    {
        ySwitch = -1.0f;
        y = -y;
    }

    const float aOverB = A / B;
    const float bOverA = B / A;
    const float aaOverBB = aOverB * aOverB;
    const float bbOverAA = bOverA * bOverA;

    const float xClamped = std::min(x, A);
    const float yClamped = std::min(y, B);
    const float clampedNorm = SafeSqrt((xClamped * xClamped) / (A * A) + (yClamped * yClamped) / (B * B));
    if (clampedNorm <= kFloatEps)
    {
        x = 0.0f;
        y = 0.0f;
        return;
    }

    float cx = xClamped / clampedNorm;
    float cy = yClamped / clampedNorm;

    float cosTheta = Clamp(cx / A, 0.0f, 1.0f);
    float t = SafeSqrt((1.0f - cosTheta) / (1.0f + cosTheta));

    unsigned int iter = 0;
    float deltaT = 0.0f;
    do
    {
        ++iter;
        const float xSubCx = x - cx;
        const float ySubCy = y - cy;
        const float dThetaByDt = 1.0f + cx / A;
        const float d2ThetaByDt = -cy / B;

        const float fDash = 2.0f * (aOverB * xSubCx * cy - bOverA * ySubCy * cx);
        float fDDash = 2.0f * (bbOverAA * cx * cx + aaOverBB * cy * cy + xSubCx * cx + ySubCy * cy);
        fDDash = fDDash * dThetaByDt + fDash * d2ThetaByDt;

        if (std::fabs(fDDash) <= 1.0e-12f)
            break;

        deltaT = fDash / fDDash;
        t = Clamp(t - deltaT, 0.0f, 1.0f);

        const float t2 = t * t;
        const float t2Plus1 = 1.0f + t2;
        cosTheta = (1.0f - t2) / t2Plus1;
        const float sinTheta = 2.0f * t / t2Plus1;
        cx = A * cosTheta;
        cy = B * sinTheta;
    } while (std::fabs(deltaT) > 1.0e-7f && iter < kMaxIterations);

    x = cx * xSwitch;
    y = cy * ySwitch;
}

Vec3 LevelVector(const Vec3& v, const Vec3& upAxis, float heightAlongUp)
{
    const float proj = v.Dot(upAxis);
    return v + upAxis * (heightAlongUp - proj);
}

float HorizontalDistance(const Vec3& a, const Vec3& b, const Vec3& upAxis)
{
    const Vec3 diff = LevelVector(a - b, upAxis, 0.0f);
    return diff.Length();
}

Vec3 GetOrthogonalUnitVector(const Vec3& u)
{
    Vec3 v;
    if (u.x > 0.5f || u.x < -0.5f || u.y > 0.5f || u.y < -0.5f)
        v = {u.y, -u.x, 0.0f};
    else
        v = {0.0f, u.z, -u.y};
    return v.Normalized({1.0f, 0.0f, 0.0f});
}

void SeparateFootTargets(Vec3& leftFoot, Vec3& rightFoot, float minDistance)
{
    Vec3 leftToRight = rightFoot - leftFoot;
    const float dist = leftToRight.Length();
    if (dist < minDistance)
    {
        leftToRight.NormalizeInPlace();
        leftFoot += leftToRight * ((dist - minDistance) * 0.5f);
        rightFoot += leftToRight * ((minDistance - dist) * 0.5f);
    }
}

void ConstrainFootTargets(Vec3& leftFoot, Vec3& rightFoot, float maxDistance, Vec3 balancePoint)
{
    const Vec3 leftToRight = rightFoot - leftFoot;
    const float dist = leftToRight.Length();

    balancePoint.z = leftFoot.z;
    Vec3 leftToCom = balancePoint - leftFoot;
    float distL = std::max(leftToCom.Length(), 0.002f);
    leftToCom.NormalizeInPlace();

    balancePoint.z = rightFoot.z;
    Vec3 rightToCom = balancePoint - rightFoot;
    float distR = std::max(rightToCom.Length(), 0.002f);
    rightToCom.NormalizeInPlace();

    if (dist > maxDistance)
    {
        leftFoot += leftToCom * ((dist - maxDistance) * distL / (distL + distR));
        rightFoot += rightToCom * ((dist - maxDistance) * distR / (distL + distR));
    }
}

float ComputeVelocityTurnAngle(
    float dirSign,
    const Mat34& pelvisFrame,
    const Vec3& velocity,
    const Vec3& comAngVel,
    bool dualFacing,
    bool incremental)
{
    constexpr float kTwistAmount = 0.025f;

    // In canonical pelvis part frame: basis 1 (forward) = pelvis right, basis 2 (up) = pelvis back/forward axis
    const Vec3 right = pelvisFrame.forward;
    const Vec3 forward = pelvisFrame.up;

    Vec3 newVec = velocity;
    if (incremental)
    {
        const Vec3 rot = comAngVel * (-0.2f);
        const Quat q = Quat::FromRotationVector(rot);
        newVec = q.Rotate(velocity);
    }

    const float dotX = -right.Dot(newVec);
    const float dotZ = forward.Dot(newVec);
    float angle = std::atan2(-dotZ, dirSign * dotX);

    if (dualFacing)
    {
        const float gt = angle - 0.5f * kPi;
        const float lt = angle + 0.5f * kPi;
        angle = SelectNonNeg(angle, gt, lt);
    }
    else
    {
        angle -= 0.5f * kPi;
        if (angle < -kPi)
            angle += kTwoPi;
        if (angle > kPi * 0.8f || angle < -kPi * 0.8f)
            angle = 0.0f;
    }

    if (incremental)
    {
        angle *= std::min(velocity.Length(), 1.0f);
        return angle * kTwistAmount;
    }
    return angle;
}

void ClampFootTargetToPelvisReach(
    Vec3& target,
    const Vec3& upAxis,
    const Mat34& pelvisFrame,
    float lean1Extent,
    float lean2Extent)
{
    lean1Extent *= 2.0f * 0.75f;
    lean2Extent *= 2.0f * 1.25f;
    constexpr float kLegLength = 0.4f;

    Vec3 centre = pelvisFrame.pos;
    Vec3 forward = pelvisFrame.up;
    Vec3 right = pelvisFrame.forward;

    const float pitch = upAxis.Dot(forward);
    const float roll = upAxis.Dot(right);

    forward = (forward - upAxis * pitch).Normalized({0.0f, 1.0f, 0.0f});
    right = forward.Cross(upAxis);

    centre += forward * (pitch * kLegLength);
    centre += right * (roll * kLegLength);

    // Project target onto ellipse in horizontal plane at target height
    right = forward.Cross(upAxis);
    const float vh = upAxis.Dot(target);
    const float dot = upAxis.Dot(centre);
    centre += upAxis * (vh - dot);

    const Vec3 rel = target - centre;
    const float f = rel.Dot(forward);
    const float r = rel.Dot(right);
    const float l1 = std::max(kFloatEps, lean1Extent);
    const float l2 = std::max(kFloatEps, lean2Extent);
    float scale = SafeSqrt((f / l1) * (f / l1) + (r / l2) * (r / l2));
    scale = std::min(1.0f / (scale + kFloatEps), 1.0f);

    target = centre + forward * (scale * f) + right * (scale * r);
}

float EvaluateFootRectSupport(
    const Vec3& queryPoint,
    const Mat34* leftFoot,
    const Mat34* rightFoot,
    float footHalfWidth,
    float footHalfLength,
    const Vec3& upAxis,
    Vec3* outNearestPoint)
{
    if (!leftFoot && !rightFoot)
    {
        if (outNearestPoint)
            *outNearestPoint = queryPoint;
        return 0.0f;
    }
    if (!leftFoot)
        leftFoot = rightFoot;
    else if (!rightFoot)
        rightFoot = leftFoot;

    // Heel-ward axis of a foot: basis 'up' on a canonical rig foot (axis c points back), or minus
    // basis 'forward' on a Z-up foot, whose 'up' is vertical and cannot span the sole.
    auto footBackAxis = [&](const Mat34& m) -> Vec3 {
        if (std::fabs(m.up.Dot(upAxis)) < 0.7f)
            return m.up;
        return -m.forward;
    };
    const Vec3 leftBack = footBackAxis(*leftFoot);
    const Vec3 rightBack = footBackAxis(*rightFoot);
    const Vec3 backLeft = leftFoot->pos - leftFoot->right * footHalfWidth + leftBack * footHalfLength;
    const Vec3 frontLeft = leftFoot->pos - leftFoot->right * footHalfWidth - leftBack * footHalfLength;
    const Vec3 frontRight = rightFoot->pos + rightFoot->right * footHalfWidth - rightBack * footHalfLength;
    const Vec3 backRight = rightFoot->pos + rightFoot->right * footHalfWidth + rightBack * footHalfLength;

    const Vec3 forwards = (frontRight - frontLeft).Cross(upAxis).Normalized();
    const Vec3 right = (backRight - frontRight).Cross(upAxis).Normalized();
    const Vec3 backwards = (backLeft - backRight).Cross(upAxis).Normalized();
    const Vec3 left = (frontLeft - backLeft).Cross(upAxis).Normalized();

    const float insideForwards = (queryPoint - frontRight).Dot(forwards);
    const float insideRight = (queryPoint - frontRight).Dot(right);
    const float insideBackwards = (queryPoint - backLeft).Dot(backwards);
    const float insideLeft = (queryPoint - backLeft).Dot(left);
    const float insideness = std::min(insideForwards, std::min(insideRight, std::min(insideBackwards, insideLeft)));

    if (outNearestPoint)
    {
        const Vec3 middle = (leftFoot->pos + rightFoot->pos) * 0.5f;
        *outNearestPoint = queryPoint + upAxis * (middle - queryPoint).Dot(upAxis);
        if (insideness < 0.0f)
        {
            Vec3 segStart = backLeft;
            Vec3 segEnd = frontLeft;
            if (insideLeft < 0.0f && insideLeft < insideForwards && insideLeft < insideBackwards)
            {
                segEnd = frontLeft;
                segStart = backLeft;
            }
            else if (insideRight < 0.0f && insideRight < insideForwards && insideRight < insideBackwards)
            {
                segEnd = frontRight;
                segStart = backRight;
            }
            else if (insideForwards < 0.0f)
            {
                segEnd = frontRight;
                segStart = frontLeft;
            }
            else if (insideBackwards < 0.0f)
            {
                segEnd = backRight;
                segStart = backLeft;
            }
            const Vec3 dir = segEnd - segStart;
            const float denom = std::max(1.0e-10f, dir.LengthSq());
            const float t = (*outNearestPoint - segStart).Dot(dir) / denom;
            *outNearestPoint = segStart + dir * Clamp(t, 0.0f, 1.0f);
        }
    }
    return insideness;
}

namespace
{
struct GrahamVertex
{
    Vec3 v;
    float angle = 0.0f;
};

float PolarAngle(const Vec3& v, const Vec3& up, const Vec3& side)
{
    if (v.LengthSq() == 0.0f)
        return 0.0f;
    const Vec3 fwd = side.Cross(up);
    return std::atan2(v.Dot(side), v.Dot(fwd));
}

float IsPointLeftOfLine(const Vec3& p0, const Vec3& p1, const Vec3& p2, const Vec3& normal)
{
    const Vec3 cross = normal.Cross(p2 - p1);
    return cross.Dot(p0 - p1);
}

int BuildConvexHull3DProjected(
    Vec3* points,
    int numPoints,
    const Vec3& up,
    Vec3* outCorners,
    int maxCorners)
{
    if (numPoints <= 2 || maxCorners < 3)
        return 0;

    const Vec3 side = GetOrthogonalUnitVector(up);
    int lowIndex = 0;
    points[0] = LevelVector(points[0], up, 0.0f);
    for (int i = 1; i < numPoints; ++i)
    {
        points[i] = LevelVector(points[i], up, 0.0f);
        if (points[i].Dot(side) < points[lowIndex].Dot(side))
        {
            lowIndex = i;
        }
    }

    GrahamVertex sorted[32];
    const int capped = std::min(numPoints, 32);
    sorted[0].v = points[lowIndex];
    int j = 1;
    for (int i = 0; i < capped; ++i)
    {
        if (i != lowIndex)
        {
            sorted[j].v = points[i] - sorted[0].v;
            sorted[j].angle = PolarAngle(sorted[j].v, up, side);
            ++j;
        }
    }

    std::sort(sorted + 1, sorted + capped, [](const GrahamVertex& a, const GrahamVertex& b) {
        if (a.angle != b.angle)
            return a.angle < b.angle;
        return a.v.LengthSq() < b.v.LengthSq();
    });

    for (int i = 1; i < capped; ++i)
    {
        sorted[i].v += sorted[0].v;
    }

    outCorners[0] = sorted[0].v;
    outCorners[1] = sorted[1].v;
    int outCount = 2;
    int i = 2;
    while (i < capped)
    {
        if (outCount > 1)
        {
            if (IsPointLeftOfLine(outCorners[outCount - 2], outCorners[outCount - 1], sorted[i].v, up) > 0.0f)
            {
                if (outCount < maxCorners)
                    outCorners[outCount++] = sorted[i++].v;
                else
                    ++i;
            }
            else
            {
                --outCount;
            }
        }
        else
        {
            outCorners[outCount++] = sorted[i++].v;
        }
    }
    return outCount;
}

float PolygonDistanceToPoint(
    const Vec3* corners,
    int numCorners,
    const Vec3& position,
    const Vec3& normal,
    Vec3* closestPointInPolygon)
{
    if (closestPointInPolygon)
        *closestPointInPolygon = position;

    float maxDistance = 0.0f;
    Vec3 toClosest = Vec3::Zero();

    if (numCorners > 1)
    {
        for (int i = 0; i < numCorners; ++i)
        {
            const int j = (i + 1) % numCorners;
            Vec3 outwards = (corners[j] - corners[i]).Cross(normal);
            outwards.NormalizeInPlace();
            float distance = (position - corners[i]).Dot(outwards);
            if (distance > 0.0f)
            {
                const Vec3 start = corners[i] + normal * (position - corners[i]).Dot(normal);
                const Vec3 end = corners[j] + normal * (position - corners[j]).Dot(normal);
                const Vec3 toEnd = end - start;
                const float t = Clamp((position - start).Dot(toEnd) / (toEnd.LengthSq() + 1.0e-10f), 0.0f, 1.0f);
                toClosest = start + toEnd * t - position;
                distance = toClosest.Length();
                toClosest.NormalizeInPlace();
            }
            if (distance > maxDistance || i == 0)
            {
                maxDistance = distance;
                if (distance > 0.0f && closestPointInPolygon)
                {
                    *closestPointInPolygon = position + toClosest * distance;
                }
            }
        }
    }
    else if (numCorners == 1)
    {
        toClosest = corners[0] + normal * (position - corners[0]).Dot(normal) - position;
        maxDistance = toClosest.Length();
        toClosest.NormalizeInPlace();
        if (maxDistance > 0.0f && closestPointInPolygon)
        {
            *closestPointInPolygon = position + toClosest * maxDistance;
        }
    }
    else
    {
        maxDistance = 999999.0f;
    }
    return maxDistance;
}
} // namespace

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
    Vec3* outClosestPoint)
{
    if (!leftFoot && !rightFoot)
    {
        if (outClosestPoint)
            *outClosestPoint = queryPoint;
        return 0.0f;
    }

    int numPoints = 8;
    Vec3 supportPoints[10];
    if (!leftFoot)
    {
        leftFoot = rightFoot;
        numPoints = 4;
    }
    else if (!rightFoot)
    {
        rightFoot = leftFoot;
        numPoints = 4;
    }

    // Determine horizontal foot longitudinal axis automatically:
    // If basis 'up' (axis c) is mostly horizontal (canonical rig foot), use c;
    // otherwise (Z-up foot where axis c is vertical), fall back to basis 'forward' (axis b).
    auto getFootLenAxis = [&](const Mat34& m) -> Vec3 {
        if (std::fabs(m.up.Dot(upAxis)) < 0.7f)
            return m.up;
        return m.forward;
    };

    const Vec3 leftLen = getFootLenAxis(*leftFoot);
    supportPoints[0] = leftFoot->pos - leftFoot->right * footHalfWidth + leftLen * footHalfLength;
    supportPoints[1] = leftFoot->pos - leftFoot->right * footHalfWidth - leftLen * footHalfLength;
    supportPoints[2] = leftFoot->pos + leftFoot->right * footHalfWidth + leftLen * footHalfLength;
    supportPoints[3] = leftFoot->pos + leftFoot->right * footHalfWidth - leftLen * footHalfLength;

    float avgHeight = leftFoot->pos.Dot(upAxis);
    int heightCount = 1;

    if (numPoints == 8)
    {
        const Vec3 rightLen = getFootLenAxis(*rightFoot);
        supportPoints[4] = rightFoot->pos - rightFoot->right * footHalfWidth + rightLen * footHalfLength;
        supportPoints[5] = rightFoot->pos - rightFoot->right * footHalfWidth - rightLen * footHalfLength;
        supportPoints[6] = rightFoot->pos + rightFoot->right * footHalfWidth + rightLen * footHalfLength;
        supportPoints[7] = rightFoot->pos + rightFoot->right * footHalfWidth - rightLen * footHalfLength;
        avgHeight += rightFoot->pos.Dot(upAxis);
        heightCount++;
    }

    if (leftHand && leftHandGrounded && rightHand && rightHandGrounded)
    {
        supportPoints[numPoints++] = leftHand->pos;
        supportPoints[numPoints++] = rightHand->pos;
    }
    else if (leftHand && leftHandGrounded)
    {
        supportPoints[numPoints++] = leftHand->pos;
    }
    else if (rightHand && rightHandGrounded)
    {
        supportPoints[numPoints++] = rightHand->pos;
    }

    Vec3 corners[32];
    const int numCorners = BuildConvexHull3DProjected(supportPoints, numPoints, upAxis, corners, 32);
    const Vec3 leveledQuery = LevelVector(queryPoint, upAxis, 0.0f);
    Vec3 nearest{};
    const float signedDist = PolygonDistanceToPoint(corners, numCorners, leveledQuery, upAxis, &nearest);
    if (outClosestPoint)
    {
        *outClosestPoint = LevelVector(nearest, upAxis, avgHeight / static_cast<float>(heightCount));
    }
    return signedDist;
}

void ClipSegmentToConvexPolygon2D(
    const Vec3* polygonCorners,
    int cornerCount,
    const Vec3& position,
    const Vec3& fromPosition,
    Vec3* outPoint)
{
    if (!outPoint)
        return;

    Vec3 pointOnPoly = position;
    if (polygonCorners && cornerCount > 2)
    {
        float ub[2] = {0.0f, 0.0f};
        Vec3 intersection[2];
        int intersectionsFound = 0;

        for (int i = 0; i < cornerCount; ++i)
        {
            const int j = (i + 1) % cornerCount;
            const float x1 = polygonCorners[i].x;
            const float y1 = polygonCorners[i].y;
            const float x2 = polygonCorners[j].x;
            const float y2 = polygonCorners[j].y;

            const float x3 = fromPosition.x;
            const float y3 = fromPosition.y;
            const float x4 = position.x;
            const float y4 = position.y;

            const float denom = (y4 - y3) * (x2 - x1) - (x4 - x3) * (y2 - y1);
            if (std::fabs(denom) > kFloatEps)
            {
                const float ua = ((x4 - x3) * (y1 - y3) - (y4 - y3) * (x1 - x3)) / denom;
                if (ua > 0.0f && ua <= 1.0f)
                {
                    intersection[intersectionsFound].x = x1 + ua * (x2 - x1);
                    intersection[intersectionsFound].y = y1 + ua * (y2 - y1);
                    intersection[intersectionsFound].z = position.z;
                    ub[intersectionsFound] = ((x2 - x1) * (y1 - y3) - (y2 - y1) * (x1 - x3)) / denom;
                    intersectionsFound++;
                }
            }
            if (intersectionsFound == 2)
                break;
        }

        if (intersectionsFound == 2)
        {
            if (ub[0] > 0.0f && ub[1] > 0.0f)
            {
                if (ub[0] < 1.0f || ub[1] < 1.0f)
                {
                    pointOnPoly = (ub[0] <= ub[1]) ? intersection[0] : intersection[1];
                }
            }
            else if (!(ub[0] < 0.0f && ub[1] < 0.0f))
            {
                int i = 0;
                int j = 1;
                if (std::fabs(ub[0]) > std::fabs(ub[1]))
                {
                    i = 1;
                    j = 0;
                }
                if (!(ub[i] < 1.0f && ub[i] > ub[j]))
                {
                    pointOnPoly = intersection[i];
                }
            }
        }
    }

    *outPoint = pointOnPoly;
}

} // namespace ppa

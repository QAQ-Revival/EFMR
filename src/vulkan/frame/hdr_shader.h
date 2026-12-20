#pragma once
#include <string_view>

namespace ef {
// HDR10 encoding pass. hdr_math.h is its CPU reference; keep both in step.
inline constexpr std::string_view hdrShader=R"hlsl(
#ifdef VERTEX_SHADER
float4 main(uint vertex : SV_VertexID) : SV_Position {
    float2 corner = float2((vertex << 1) & 2, vertex & 2);
    return float4(corner * 2.0 - 1.0, 0.0, 1.0);
}
#endif

#ifdef PIXEL_SHADER
// RGB is the game's sRGB-encoded SDR picture, A the screen interface coverage.
Texture2D<float4> standIn : register(t0);
// Linear scene colour before LogC, and the game's 32-slice grading strip.
Texture2D<float4> scene : register(t1);
Texture2D<float4> grading : register(t2);
SamplerState linearClamp : register(s0);
struct Settings {
    float4 scaleBias;
    float2 extent;
    float2 lutSize;
    float paperWhite;
    float peak;
    float highlights;
    uint flags;  // 1 = scene valid this frame, 2 = gamma 2.2 for SDR content
    float uiWhite;
};
[[vk::push_constant]] ConstantBuffer<Settings> config;

float max3(float3 v) {return max(v.x, max(v.y, v.z));}
float srgbDecode1(float v) {return v <= 0.04045 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);}
float srgbEncode1(float v) {return v <= 0.0031308 ? v * 12.92 : 1.055 * pow(v, 1.0 / 2.4) - 0.055;}
float3 srgbDecode(float3 v) {return float3(srgbDecode1(v.x), srgbDecode1(v.y), srgbDecode1(v.z));}
float3 srgbEncode(float3 v) {return float3(srgbEncode1(v.x), srgbEncode1(v.y), srgbEncode1(v.z));}

float tone(float x) {return x * (2.785085 * x + 0.107772) / (x * (2.936045 * x + 0.887122) + 0.806889);}
float toneInverse(float y) {
    y = clamp(y, 0.0, 0.94);
    float a = 2.785085 - y * 2.936045, b = 0.107772 - y * 0.887122, c = y * 0.806889;
    float root = sqrt(b * b + 4.0 * a * c);
    // Rationalised while b is positive, where -b + root cancels.
    return b >= 0.0 ? 2.0 * c / (b + root) : (root - b) / (2.0 * a);
}
float extended(float x) {return x < 0.267010625 ? tone(x) : 0.9174704430474515 * x - 0.06355161968502177;}

float3 grade(float3 c) {
    float3 logc = clamp(log2(max(c * 5.555556 + 0.047996, 0.0)) * 0.30103 * 0.244161 + 0.386036, 0.0, 1.0);
    float3 p = float3(1.0 / config.lutSize.x, 1.0 / config.lutSize.y, config.lutSize.y - 1.0);
    float slice = logc.z * p.z;
    float shift = floor(slice);
    float2 uv = logc.xy * p.z * p.xy + p.xy * 0.5;
    uv.x += shift * p.y;
    float3 a = grading.SampleLevel(linearClamp, uv, 0).rgb;
    float3 b = grading.SampleLevel(linearClamp, uv + float2(p.y, 0.0), 0).rgb;
    return lerp(a, b, slice - shift);
}

float gamma22(float v) {
    v = max(v, 0.0);
    return v <= 1.0 ? pow(srgbEncode1(v), 2.2) : v;
}

float3 pq(float3 y) {
    const float m1 = 0.1593017578125, m2 = 78.84375, c1 = 0.8359375, c2 = 18.8515625, c3 = 18.6875;
    float3 p = pow(max(y, 0.0), m1);
    return pow((c1 + c2 * p) / (1.0 + c3 * p), m2);
}

float4 main(float4 position : SV_Position) : SV_Target0 {
    float4 C = standIn.Load(int3(int2(position.xy), 0));
    float3 base = srgbDecode(C.rgb);
    float3 result = base;
    float sceneWeight = 1.0 - C.a;
    // Opaque UI has no scene contribution, even over a bright effect.
    [branch] if ((config.flags & 1u) != 0u && C.a < 1.0) {
        float2 uv = position.xy / config.extent * config.scaleBias.xy + config.scaleBias.zw;
        float3 c = scene.SampleLevel(linearClamp, uv, 0).rgb;
        float3 sdr = grade(c);
        // Per-channel curve: the largest channel tells how far into the shoulder it went.
        float v = max3(sdr);
        // A pixel without screen interface must match the predicted scene,
        // otherwise world-space interface or a misalignment is on top.
        float d = max3(abs(C.rgb - srgbEncode(sdr)));
        float w = C.a < 1.0 / 255.0 ? 1.0 - smoothstep(2.0 / 255.0, 8.0 / 255.0, d) : 1.0;
        float k = (1.0 - C.a) * w;
        sceneWeight = k;
        float g = 1.0;
        if (k > 0.0 && v > 1e-5 && config.highlights > 0.0) {
            float x = toneInverse(v);
            // The second LUT lookup has zero weight below the shoulder
            // and is identical to the first for an unscaled input.
            [branch] if (v > 0.55 && max3(c) > 0.5) {
                float m = 0.5 / max3(c);
                float bracket = toneInverse(max3(grade(c * m))) / m;
                x = lerp(x, bracket, smoothstep(0.55, 0.8, v));
            }
            g = pow(max(extended(x) / v, 1.0), 0.5 * config.highlights);
        }
        float3 h = sdr * g;
        // Pure scene pixels take the unquantised result.
        result = base + (h - sdr) * k + (sdr - base) * smoothstep(0.98, 1.0, k);
    }
    if ((config.flags & 2u) != 0u) result = float3(gamma22(result.x), gamma22(result.y), gamma22(result.z));
    float white = lerp(config.uiWhite, config.paperWhite, sceneWeight);
    float3 nits = result * white;
    float mx = max3(nits), ks = min(white, 0.75 * config.peak);
    if (mx > ks) {
        float span = log2(config.peak / ks);
        float t = min(log2(mx / ks) / (3.0 * span), 1.0);
        float stops = span * t * (3.0 + t * (t - 3.0));
        nits *= min(ks * exp2(stops), config.peak) / mx;
    }
    float3x3 toBt2020 = float3x3(
        0.627403896, 0.329283039, 0.0433130657,
        0.0690972894, 0.919540395, 0.0113623156,
        0.0163914389, 0.0880133077, 0.895595253);
    return float4(pq(mul(toBt2020, nits) / 10000.0), 1.0);
}
#endif
)hlsl";
}

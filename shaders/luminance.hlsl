cbuffer Display : register(b0)
{
    uint2 resolution;
    uint hdr;
    uint toneMap;
    float blackNits;
    uint frameTag;
};

float4 FullScreen(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? 3.0 : -1.0, 0.0, 1.0);
}

float3 spheres(float2 uv)
{
    float2 p = (uv - float2(0.5, 0.40)) * resolution / min(resolution.y, resolution.x * 0.56);
    float3 wall = lerp(float3(1, 6, 12), float3(18, 6, 2), saturate(p.x + 0.5));
    float3 color = wall * (0.08 + 1.6 * exp(-16.0 * abs(p.y - 0.12)));
    static const float3 metals[3] = {
        float3(0.07, 0.60, 0.74), float3(0.83, 0.85, 0.89), float3(0.96, 0.39, 0.10)
    };
    [unroll]
    for (int i = 0; i < 3; ++i)
    {
        float2 q = (p - float2((i - 1) * 0.49, 0.0)) / 0.217;
        float2 shadow = (q - float2(0, 1.0)) * float2(1.4, 9.0);
        color *= 1.0 - 0.98 * exp(-dot(shadow, shadow));
        if (dot(q, q) <= 1.0)
        {
            float3 n = float3(q.x, -q.y, sqrt(saturate(1.0 - dot(q, q))));
            float3 r = reflect(float3(0, 0, -1), n);
            float3 tint = lerp(metals[i], 1.0, pow(saturate(1.0 - n.z), 5.0));
            float sky = 1.5 + 95.0 * saturate(r.y) + 8.0 * saturate(-r.y);
            float key = 1.0 - smoothstep(0.085, 0.12, abs(r.x + 0.48));
            key *= smoothstep(-0.2, 0.1, r.y) * smoothstep(0.1, 0.4, r.z);
            float rim = 1.0 - smoothstep(0.025, 0.075, abs(r.x - 0.84));
            rim *= smoothstep(-0.45, -0.2, r.y);
            color = tint * (sky + 1650.0 * key + 620.0 * rim);
        }
    }
    return color;
}

// Linear Rec.709, in nits. The bottom two strips are independent of the lighting.
float3 studio(float2 uv)
{
    static const float steps[8] = {0.0, 0.1, 1.0, 10.0, 100.0, 203.0, 400.0, 1000.0};
    float3 color = 0.0;
    if (uv.y >= 0.875)
        color = steps[min((uint)(uv.x * 8.0), 7u)];
    else if (uv.y >= 0.8125)
    {
        if (uv.x < 1.0 / 3.0) color = float3(100, 0, 0);
        else if (uv.x < 2.0 / 3.0) color = float3(0, 100, 0);
        else color = float3(0, 0, 100);
    }
    else
        color = spheres(uv);
    return color;
}

float3 pq(float3 nits)
{
    // SMPTE ST 2084 inverse EOTF, full range.
    float3 p = pow(saturate(nits / 10000.0), 2610.0 / 16384.0);
    return pow((3424.0 / 4096.0 + (2413.0 / 128.0) * p) /
               (1.0 + (2392.0 / 128.0) * p), 2523.0 / 32.0);
}

float4 encode(float3 nits)
{
    if (hdr == 0)
        return float4(pow(saturate(nits / 100.0), 1.0 / 2.2), 1.0);

    const float3x3 to2020 = {
        0.627404, 0.329282, 0.043314,
        0.069097, 0.919540, 0.011363,
        0.016392, 0.088013, 0.895595
    };
    return float4(pq(mul(to2020, nits)), 1.0);
}

float4 DisplayScene(float4 position : SV_Position) : SV_Target
{
    float2 uv = position.xy / resolution;
    float3 nits = studio(uv);
    if (frameTag != 0 && uv.x < 0.12 && uv.y < 0.025)
    {
        uint marker = (frameTag - 1) & 3;
        if (marker == 0) nits = float3(100, 0, 0);
        else if (marker == 1) nits = float3(0, 100, 0);
        else if (marker == 2) nits = float3(0, 0, 100);
        else nits = float3(100, 100, 100);
    }
    if (toneMap != 0)
    {
        // Reinhard on the largest component, scaling all channels together.
        float peak = hdr != 0 ? 1000.0 : 100.0;
        float brightest = max(nits.r, max(nits.g, nits.b));
        nits = blackNits + nits * ((peak - blackNits) / (peak + brightest));
    }
    return encode(nits);
}

// Separately compiled control for the WARP bypass test.
float4 ReferenceScene(float4 position : SV_Position) : SV_Target
{
    return encode(studio(position.xy / resolution));
}

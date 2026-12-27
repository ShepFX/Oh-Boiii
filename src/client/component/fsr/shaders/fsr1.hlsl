// AMD FidelityFX Super Resolution 1 (EASU upscaling and RCAS sharpening) as
// Direct3D 11 pixel shaders. The filters are AMD's, taken from ffx_fsr1.h with
// the cross-API macros written out as plain HLSL. The entry points at the end
// are ours. Run compile.sh after changing this file.
//
// Copyright (c) 2022 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.

float ffxApproximateReciprocal(float a)
{
    return asfloat(0x7ef07ebbu - asuint(a));
}
float ffxApproximateReciprocalMedium(float value)
{
    float b = asfloat(0x7ef19fffu - asuint(value));
    return b * (-b * value + 2.0);
}
float ffxApproximateReciprocalSquareRoot(float a)
{
    return asfloat(0x5f347d74u - (asuint(a) >> 1u));
}
float  ffxMin3(float a, float b, float c) { return min(a, min(b, c)); }
float  ffxMax3(float a, float b, float c) { return max(a, max(b, c)); }
float3 ffxMin3(float3 a, float3 b, float3 c) { return min(a, min(b, c)); }
float3 ffxMax3(float3 a, float3 b, float3 c) { return max(a, max(b, c)); }

cbuffer constants : register(b0)
{
    uint4 easu_con0;
    uint4 easu_con1;
    uint4 easu_con2;
    uint4 easu_con3;
    uint4 rcas_con;
    float2 output_texel;
    uint linear_output;
    uint padding;
};

// EASU reads the small picture. RCAS reads the upscaled one, and takes alpha
// from the small one because neither filter carries it.
Texture2D<float4> source : register(t0);
Texture2D<float4> small_source : register(t1);
SamplerState linear_clamp : register(s0);

float4 FsrEasuRF(float2 p) { return source.GatherRed(linear_clamp, p); }
float4 FsrEasuGF(float2 p) { return source.GatherGreen(linear_clamp, p); }
float4 FsrEasuBF(float2 p) { return source.GatherBlue(linear_clamp, p); }

// Loads outside the picture return black, which would darken its border
float4 FsrRcasLoadF(int2 p)
{
    int2 size;
    source.GetDimensions(size.x, size.y);
    return source.Load(int3(clamp(p, 0, size - 1), 0));
}
void FsrRcasInputF(inout float r, inout float g, inout float b) {}

// Filtering for a given tap for the scalar.
void fsrEasuTapFloat(
    inout float3 accumulatedColor,   // Accumulated color, with negative lobe.
    inout float accumulatedWeight,    // Accumulated weight.
    in float2 pixelOffset,           // Pixel offset from resolve position to tap.
    in float2 gradientDirection,     // Gradient direction.
    in float2 length,                // Length.
    in float negativeLobeStrength,    // Negative lobe strength.
    in float clippingPoint,           // Clipping point.
    in float3 color)                 // Tap color.
{
    // Rotate offset by direction.
    float2 rotatedOffset;
    rotatedOffset.x = (pixelOffset.x * (gradientDirection.x)) + (pixelOffset.y * gradientDirection.y);
    rotatedOffset.y = (pixelOffset.x * (-gradientDirection.y)) + (pixelOffset.y * gradientDirection.x);

    // Anisotropy.
    rotatedOffset *= length;

    // Compute distance^2.
    float distanceSquared = rotatedOffset.x * rotatedOffset.x + rotatedOffset.y * rotatedOffset.y;

    // Limit to the window as at corner, 2 taps can easily be outside.
    distanceSquared = min(distanceSquared, clippingPoint);

    // Approximation of lancos2 without sin() or rcp(), or sqrt() to get x.
    //  (25/16 * (2/5 * x^2 - 1)^2 - (25/16 - 1)) * (1/4 * x^2 - 1)^2
    //  |_______________________________________|   |_______________|
    //                   base                             window
    // The general form of the 'base' is,
    //  (a*(b*x^2-1)^2-(a-1))
    // Where 'a=1/(2*b-b^2)' and 'b' moves around the negative lobe.
    float weightB = float(2.0 / 5.0) * distanceSquared + float(-1.0);
    float weightA = negativeLobeStrength * distanceSquared + float(-1.0);
    weightB *= weightB;
    weightA *= weightA;
    weightB = float(25.0 / 16.0) * weightB + float(-(25.0 / 16.0 - 1.0));
    float weight = weightB * weightA;

    // Do weighted average.
    accumulatedColor += color * weight;
    accumulatedWeight += weight;
}

// Accumulate direction and length.
void fsrEasuSetFloat(
    inout float2 direction,
    inout float length,
    in float2 pp,
    in bool biS,
    in bool biT,
    in bool biU,
    in bool biV,
    in float lA,
    in float lB,
    in float lC,
    in float lD,
    in float lE)
{
    // Compute bilinear weight, branches factor out as predicates are compiler time immediates.
    //  s t
    //  u v
    float weight = float(0.0);
    if (biS)
        weight = (float(1.0) - pp.x) * (float(1.0) - pp.y);
    if (biT)
        weight = pp.x * (float(1.0) - pp.y);
    if (biU)
        weight = (float(1.0) - pp.x) * pp.y;
    if (biV)
        weight = pp.x * pp.y;

    // Direction is the '+' diff.
    //    a
    //  b c d
    //    e
    // Then takes magnitude from abs average of both sides of 'c'.
    // Length converts gradient reversal to 0, smoothly to non-reversal at 1, shaped, then adding horz and vert terms.
    float dc = lD - lC;
    float cb = lC - lB;
    float lengthX = max(abs(dc), abs(cb));
    lengthX = ffxApproximateReciprocal(lengthX);
    float directionX = lD - lB;
    direction.x += directionX * weight;
    lengthX = saturate(abs(directionX) * lengthX);
    lengthX *= lengthX;
    length += lengthX * weight;

    // Repeat for the y axis.
    float ec = lE - lC;
    float ca = lC - lA;
    float lengthY = max(abs(ec), abs(ca));
    lengthY = ffxApproximateReciprocal(lengthY);
    float directionY = lE - lA;
    direction.y += directionY * weight;
    lengthY = saturate(abs(directionY) * lengthY);
    lengthY *= lengthY;
    length += lengthY * weight;
}

/// Apply edge-aware spatial upsampling using 32bit floating point precision calculations.
///
/// @param [out] outPixel               The computed color of a pixel.
/// @param [in]  integerPosition        Integer pixel position within the output.
/// @param [in]  con0                   The first constant value generated by <c><i>ffxFsrPopulateEasuConstants</i></c>.
/// @param [in]  con1                   The second constant value generated by <c><i>ffxFsrPopulateEasuConstants</i></c>.
/// @param [in]  con2                   The third constant value generated by <c><i>ffxFsrPopulateEasuConstants</i></c>.
/// @param [in]  con3                   The fourth constant value generated by <c><i>ffxFsrPopulateEasuConstants</i></c>.
///
/// @ingroup FSR
void ffxFsrEasuFloat(
    out float3 pix,
    in uint2 ip,
    in uint4 con0,
    in uint4 con1,
    in uint4 con2,
    in uint4 con3)
{
    // Get position of 'f'.
    float2 pp = float2(ip) * asfloat(con0.xy) + asfloat(con0.zw);
    float2 fp = floor(pp);
    pp -= fp;

    // 12-tap kernel.
    //    b c
    //  e f g h
    //  i j k l
    //    n o
    // Gather 4 ordering.
    //  a b
    //  r g
    // For packed FP16, need either {rg} or {ab} so using the following setup for gather in all versions,
    //    a b    <- unused (z)
    //    r g
    //  a b a b
    //  r g r g
    //    a b
    //    r g    <- unused (z)
    // Allowing dead-code removal to remove the 'z's.
    float2 p0 = fp * asfloat(con1.xy) + asfloat(con1.zw);

    // These are from p0 to avoid pulling two constants on pre-Navi hardware.
    float2 p1    = p0 + asfloat(con2.xy);
    float2 p2    = p0 + asfloat(con2.zw);
    float2 p3    = p0 + asfloat(con3.xy);
    float4 bczzR = FsrEasuRF(p0);
    float4 bczzG = FsrEasuGF(p0);
    float4 bczzB = FsrEasuBF(p0);
    float4 ijfeR = FsrEasuRF(p1);
    float4 ijfeG = FsrEasuGF(p1);
    float4 ijfeB = FsrEasuBF(p1);
    float4 klhgR = FsrEasuRF(p2);
    float4 klhgG = FsrEasuGF(p2);
    float4 klhgB = FsrEasuBF(p2);
    float4 zzonR = FsrEasuRF(p3);
    float4 zzonG = FsrEasuGF(p3);
    float4 zzonB = FsrEasuBF(p3);

    // Simplest multi-channel approximate luma possible (luma times 2, in 2 FMA/MAD).
    float4 bczzL = bczzB * ((float4)(0.5)) + (bczzR * ((float4)(0.5)) + bczzG);
    float4 ijfeL = ijfeB * ((float4)(0.5)) + (ijfeR * ((float4)(0.5)) + ijfeG);
    float4 klhgL = klhgB * ((float4)(0.5)) + (klhgR * ((float4)(0.5)) + klhgG);
    float4 zzonL = zzonB * ((float4)(0.5)) + (zzonR * ((float4)(0.5)) + zzonG);

    // Rename.
    float bL = bczzL.x;
    float cL = bczzL.y;
    float iL = ijfeL.x;
    float jL = ijfeL.y;
    float fL = ijfeL.z;
    float eL = ijfeL.w;
    float kL = klhgL.x;
    float lL = klhgL.y;
    float hL = klhgL.z;
    float gL = klhgL.w;
    float oL = zzonL.z;
    float nL = zzonL.w;

    // Accumulate for bilinear interpolation.
    float2 dir = ((float2)(0.0));
    float  len = float(0.0);
    fsrEasuSetFloat(dir, len, pp, true,  false, false, false, bL, eL, fL, gL, jL);
    fsrEasuSetFloat(dir, len, pp, false, true,  false, false, cL, fL, gL, hL, kL);
    fsrEasuSetFloat(dir, len, pp, false, false, true,  false, fL, iL, jL, kL, nL);
    fsrEasuSetFloat(dir, len, pp, false, false, false, true,  gL, jL, kL, lL, oL);

    // Normalize with approximation, and cleanup close to zero.
    float2 dir2 = dir * dir;
    float dirR = dir2.x + dir2.y;
    uint zro  = dirR < float(1.0 / 32768.0);
    dirR = ffxApproximateReciprocalSquareRoot(dirR);
    dirR = zro ? float(1.0) : dirR;
    dir.x = zro ? float(1.0) : dir.x;
    dir *= ((float2)(dirR));

    // Transform from {0 to 2} to {0 to 1} range, and shape with square.
    len = len * float(0.5);
    len *= len;

    // Stretch kernel {1.0 vert|horz, to sqrt(2.0) on diagonal}.
    float stretch = (dir.x * dir.x + dir.y * dir.y) * ffxApproximateReciprocal(max(abs(dir.x), abs(dir.y)));

    // Anisotropic length after rotation,
    //  x := 1.0 lerp to 'stretch' on edges
    //  y := 1.0 lerp to 2x on edges
    float2 len2 = float2(float(1.0) + (stretch - float(1.0)) * len, float(1.0) + float(-0.5) * len);

    // Based on the amount of 'edge',
    // the window shifts from +/-{sqrt(2.0) to slightly beyond 2.0}.
    float lob = float(0.5) + float((1.0 / 4.0 - 0.04) - 0.5) * len;

    // Set distance^2 clipping point to the end of the adjustable window.
    float clp = ffxApproximateReciprocal(lob);

    // Accumulation mixed with min/max of 4 nearest.
    //    b c
    //  e f g h
    //  i j k l
    //    n o
    float3 min4 =
        min(ffxMin3(float3(ijfeR.z, ijfeG.z, ijfeB.z), float3(klhgR.w, klhgG.w, klhgB.w), float3(ijfeR.y, ijfeG.y, ijfeB.y)),
               float3(klhgR.x, klhgG.x, klhgB.x));
    float3 max4 =
        max(ffxMax3(float3(ijfeR.z, ijfeG.z, ijfeB.z), float3(klhgR.w, klhgG.w, klhgB.w), float3(ijfeR.y, ijfeG.y, ijfeB.y)), float3(klhgR.x, klhgG.x, klhgB.x));

    // Accumulation.
    float3 aC = ((float3)(0.0));
    float  aW = float(0.0);
    fsrEasuTapFloat(aC, aW, float2(0.0, -1.0) - pp, dir, len2, lob, clp, float3(bczzR.x, bczzG.x, bczzB.x));  // b
    fsrEasuTapFloat(aC, aW, float2(1.0, -1.0) - pp, dir, len2, lob, clp, float3(bczzR.y, bczzG.y, bczzB.y));  // c
    fsrEasuTapFloat(aC, aW, float2(-1.0, 1.0) - pp, dir, len2, lob, clp, float3(ijfeR.x, ijfeG.x, ijfeB.x));  // i
    fsrEasuTapFloat(aC, aW, float2(0.0, 1.0) - pp, dir, len2, lob, clp, float3(ijfeR.y, ijfeG.y, ijfeB.y));   // j
    fsrEasuTapFloat(aC, aW, float2(0.0, 0.0) - pp, dir, len2, lob, clp, float3(ijfeR.z, ijfeG.z, ijfeB.z));   // f
    fsrEasuTapFloat(aC, aW, float2(-1.0, 0.0) - pp, dir, len2, lob, clp, float3(ijfeR.w, ijfeG.w, ijfeB.w));  // e
    fsrEasuTapFloat(aC, aW, float2(1.0, 1.0) - pp, dir, len2, lob, clp, float3(klhgR.x, klhgG.x, klhgB.x));   // k
    fsrEasuTapFloat(aC, aW, float2(2.0, 1.0) - pp, dir, len2, lob, clp, float3(klhgR.y, klhgG.y, klhgB.y));   // l
    fsrEasuTapFloat(aC, aW, float2(2.0, 0.0) - pp, dir, len2, lob, clp, float3(klhgR.z, klhgG.z, klhgB.z));   // h
    fsrEasuTapFloat(aC, aW, float2(1.0, 0.0) - pp, dir, len2, lob, clp, float3(klhgR.w, klhgG.w, klhgB.w));   // g
    fsrEasuTapFloat(aC, aW, float2(1.0, 2.0) - pp, dir, len2, lob, clp, float3(zzonR.z, zzonG.z, zzonB.z));   // o
    fsrEasuTapFloat(aC, aW, float2(0.0, 2.0) - pp, dir, len2, lob, clp, float3(zzonR.w, zzonG.w, zzonB.w));   // n

    // Normalize and dering.
    pix = min(max4, max(min4, aC * ((float3)(rcp(aW)))));
}
 void FsrRcasF(out float pixR,  // Output values, non-vector so port between RcasFilter() and RcasFilterH() is easy.
               out float pixG,
               out float pixB,
#ifdef FSR_RCAS_PASSTHROUGH_ALPHA
               out float pixA,
#endif
               uint2 ip,  // Integer pixel position in output.
               uint4 con)
 {  // Constant generated by RcasSetup().
     // Algorithm uses minimal 3x3 pixel neighborhood.
     //    b
     //  d e f
     //    h
     int2   sp = int2(ip);
     float3 b  = FsrRcasLoadF(sp + int2(0, -1)).rgb;
     float3 d  = FsrRcasLoadF(sp + int2(-1, 0)).rgb;
#ifdef FSR_RCAS_PASSTHROUGH_ALPHA
     float4 ee = FsrRcasLoadF(sp);
     float3 e  = ee.rgb;
     pixA            = ee.a;
#else
     float3 e = FsrRcasLoadF(sp).rgb;
#endif
     float3 f = FsrRcasLoadF(sp + int2(1, 0)).rgb;
     float3 h = FsrRcasLoadF(sp + int2(0, 1)).rgb;
     // Rename (32-bit) or regroup (16-bit).
     float bR = b.r;
     float bG = b.g;
     float bB = b.b;
     float dR = d.r;
     float dG = d.g;
     float dB = d.b;
     float eR = e.r;
     float eG = e.g;
     float eB = e.b;
     float fR = f.r;
     float fG = f.g;
     float fB = f.b;
     float hR = h.r;
     float hG = h.g;
     float hB = h.b;
     // Run optional input transform.
     FsrRcasInputF(bR, bG, bB);
     FsrRcasInputF(dR, dG, dB);
     FsrRcasInputF(eR, eG, eB);
     FsrRcasInputF(fR, fG, fB);
     FsrRcasInputF(hR, hG, hB);
     // Luma times 2.
     float bL = bB * float(0.5) + (bR * float(0.5) + bG);
     float dL = dB * float(0.5) + (dR * float(0.5) + dG);
     float eL = eB * float(0.5) + (eR * float(0.5) + eG);
     float fL = fB * float(0.5) + (fR * float(0.5) + fG);
     float hL = hB * float(0.5) + (hR * float(0.5) + hG);
     // Noise detection.
     float nz = float(0.25) * bL + float(0.25) * dL + float(0.25) * fL + float(0.25) * hL - eL;
     nz            = saturate(abs(nz) * ffxApproximateReciprocalMedium(ffxMax3(ffxMax3(bL, dL, eL), fL, hL) - ffxMin3(ffxMin3(bL, dL, eL), fL, hL)));
     nz            = float(-0.5) * nz + float(1.0);
     // Min and max of ring.
     float mn4R = min(ffxMin3(bR, dR, fR), hR);
     float mn4G = min(ffxMin3(bG, dG, fG), hG);
     float mn4B = min(ffxMin3(bB, dB, fB), hB);
     float mx4R = max(ffxMax3(bR, dR, fR), hR);
     float mx4G = max(ffxMax3(bG, dG, fG), hG);
     float mx4B = max(ffxMax3(bB, dB, fB), hB);
     // Immediate constants for peak range.
     float2 peakC = float2(1.0, -1.0 * 4.0);
     // Limiters, these need to be high precision RCPs.
     float hitMinR = mn4R * rcp(float(4.0) * mx4R);
     float hitMinG = mn4G * rcp(float(4.0) * mx4G);
     float hitMinB = mn4B * rcp(float(4.0) * mx4B);
     float hitMaxR = (peakC.x - mx4R) * rcp(float(4.0) * mn4R + peakC.y);
     float hitMaxG = (peakC.x - mx4G) * rcp(float(4.0) * mn4G + peakC.y);
     float hitMaxB = (peakC.x - mx4B) * rcp(float(4.0) * mn4B + peakC.y);
     float lobeR   = max(-hitMinR, hitMaxR);
     float lobeG   = max(-hitMinG, hitMaxG);
     float lobeB   = max(-hitMinB, hitMaxB);
     float lobe    = max(float(-(0.25 - (1.0 / 16.0))), min(ffxMax3(lobeR, lobeG, lobeB), float(0.0))) * asfloat(con.x);
 // Apply noise removal.
#ifdef FSR_RCAS_DENOISE
     lobe *= nz;
#endif
     // Resolve, which needs the medium precision rcp approximation to avoid visible tonality changes.
     float rcpL = ffxApproximateReciprocalMedium(float(4.0) * lobe + float(1.0));
     pixR            = (lobe * bR + lobe * dR + lobe * hR + lobe * fR + eR) * rcpL;
     pixG            = (lobe * bG + lobe * dG + lobe * hG + lobe * fG + eG) * rcpL;
     pixB            = (lobe * bB + lobe * dB + lobe * hB + lobe * fB + eB) * rcpL;
     return;
 }


float4 vs_main(uint id : SV_VertexID) : SV_Position
{
    return float4(id == 1 ? 3.0 : -1.0, id == 2 ? -3.0 : 1.0, 0.0, 1.0);
}

float4 ps_easu(float4 position : SV_Position) : SV_Target
{
    float3 color;
    ffxFsrEasuFloat(color, uint2(position.xy), easu_con0, easu_con1, easu_con2, easu_con3);
    return float4(color, 1.0);
}

// The filters work on the encoded values, so a target that encodes to sRGB by
// itself has to get linear ones back
float3 srgb_to_linear(float3 c)
{
    return c <= 0.04045 ? c / 12.92 : pow(abs((c + 0.055) / 1.055), 2.4);
}

float4 ps_rcas(float4 position : SV_Position) : SV_Target
{
    float3 color;
    FsrRcasF(color.r, color.g, color.b, uint2(position.xy), rcas_con);
    color = saturate(color);
    if (linear_output)
        color = srgb_to_linear(color);
    return float4(color, small_source.SampleLevel(linear_clamp, position.xy * output_texel, 0).a);
}

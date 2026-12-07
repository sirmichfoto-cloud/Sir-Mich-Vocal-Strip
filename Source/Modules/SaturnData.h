#pragma once
// FabFilter Saturn 2 styles, single band (fitted from tone series, sweeps and bursts).
// Per style in saturn_tables.bin (float32): master@50% (+[512], -[512]), master@100% (+[512], -[512]) on |u| = geomspace(1e-4, 1, 512), post-EQ FIR [256].
// Model: y = Q * ( 10^(B(d)/20) * F( 10^(A(d)/20) * x ) ): drive 0..50 uses master@50 (A/B at 0/25/50), 50..100 master@100 (A/B at 50/75/100).
static constexpr int satNStyles = 15, satNP = 512, satNQ = 256;
static const char* const satNames[satNStyles] { "Subtle Tube", "Clean Tube", "Warm Tube", "Broken Tube", "Subtle Tape", "Clean Tape", "Warm Tape", "Old Tape", "Subtle Saturation", "Gentle Saturation", "Heavy Saturation", "Subtle Transformer", "Gentle Transformer", "Warm Transformer", "Rectify" };
static const float satA50[satNStyles][3] {
  { -25.145f, -12.427f, 0.000f },
  { -13.132f, -5.019f, 0.000f },
  { -11.745f, -5.318f, 0.000f },
  { -30.932f, -16.461f, 0.000f },
  { -18.844f, -6.594f, 0.000f },
  { -14.693f, -7.213f, 0.000f },
  { -14.675f, -7.197f, 0.000f },
  { -20.816f, -10.382f, 0.000f },
  { -23.154f, -11.252f, 0.000f },
  { -14.669f, -7.190f, 0.000f },
  { -33.994f, -18.369f, 0.000f },
  { -7.193f, -1.229f, 0.000f },
  { -15.987f, -7.988f, 0.000f },
  { -21.997f, -10.997f, 0.000f },
  { -26.889f, -19.883f, 0.000f } };
static const float satB50[satNStyles][3] {
  { 24.236f, 12.312f, 0.000f },
  { 11.763f, 4.140f, 0.000f },
  { 11.567f, 5.067f, 0.000f },
  { 28.879f, 14.997f, 0.000f },
  { 18.096f, 6.592f, 0.000f },
  { 13.500f, 6.703f, 0.000f },
  { 14.364f, 6.729f, 0.000f },
  { 19.329f, 9.120f, 0.000f },
  { 22.335f, 11.195f, 0.000f },
  { 13.556f, 6.728f, 0.000f },
  { 25.734f, 12.112f, 0.000f },
  { 6.361f, 1.174f, 0.000f },
  { 15.041f, 7.865f, 0.000f },
  { 20.732f, 10.590f, 0.000f },
  { 8.225f, 8.225f, 0.000f } };
static const float satA100[satNStyles][3] {
  { -25.436f, -12.748f, 0.000f },
  { -16.226f, -8.305f, 0.000f },
  { -12.855f, -6.509f, 0.000f },
  { -28.941f, -13.808f, 0.000f },
  { -24.500f, -12.699f, 0.000f },
  { -14.960f, -7.505f, 0.000f },
  { -14.955f, -7.507f, 0.000f },
  { -20.867f, -10.017f, 0.000f },
  { -23.805f, -11.966f, 0.000f },
  { -14.957f, -7.503f, 0.000f },
  { -31.250f, -14.031f, 0.000f },
  { -11.928f, -5.998f, 0.000f },
  { -15.998f, -8.000f, 0.000f },
  { -22.000f, -11.004f, 0.000f },
  { -14.012f, -8.003f, 0.000f } };
static const float satB100[satNStyles][3] {
  { 23.129f, 10.922f, 0.000f },
  { 10.869f, 4.932f, 0.000f },
  { 4.586f, 0.922f, 0.000f },
  { 3.680f, 0.777f, 0.000f },
  { 23.778f, 12.013f, 0.000f },
  { 5.465f, 0.269f, 0.000f },
  { 5.775f, 0.316f, 0.000f },
  { 4.663f, -0.006f, 0.000f },
  { 22.566f, 10.962f, 0.000f },
  { 5.776f, 0.313f, 0.000f },
  { 4.344f, 0.581f, 0.000f },
  { 10.942f, 5.223f, 0.000f },
  { 12.110f, 4.822f, 0.000f },
  { 8.442f, 1.030f, 0.000f },
  { 0.055f, -0.286f, 0.000f } };
struct SatTone { int kind; float fcB, gB, qB, fcC, gC, qC; };
static const SatTone satTone[4] { { 1, 124.72f, 23.09f, 0.4727f, 119.67f, -24.04f, 0.4660f },
  { 0, 596.22f, 22.74f, 0.3133f, 596.34f, -24.10f, 0.3392f },
  { 2, 2363.58f, 22.68f, 0.5748f, 2534.76f, -24.38f, 0.5593f },
  { 2, 7104.27f, 24.50f, 0.7508f, 7815.47f, -27.89f, 0.7493f } };

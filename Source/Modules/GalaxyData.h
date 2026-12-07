#pragma once
// Generated from UADx Galaxy Tape Echo measurements (ana/gal). Do not edit by hand.
namespace sm {
struct GalSec { int kind; float fc, g, q; };
static const GalSec galHead[6] { { 3, 24.6478f, 0.0f, 2.60289f }, { 3, 60.9787f, 0.0f, 0.883008f }, { 0, 189.997f, 15.0f, 0.25f }, { 0, 1845.33f, 15.0f, 0.25f }, { 4, 4685.62f, 0.0f, 1.3607f }, { 4, 8889.34f, 0.0f, 3.80341f } };
static constexpr float galHeadGain = -19.533f;   // dB, head EQ normalised to 0 dB at 1 kHz
static const GalSec galBassCut[1] { { 1, 129.533f, -20.1385f, 0.436685f } };  static const GalSec galBassBoost[1] { { 1, 140.563f, 19.2962f, 0.456343f } };
static const GalSec galTrebCut[2] { { 2, 10289.3f, -2.20847f, 2.0f }, { 0, 8774.84f, -14.7766f, 0.356691f } };  static const GalSec galTrebBoost[2] { { 2, 2655.48f, 16.5114f, 0.45237f }, { 0, 16000.0f, 0.553079f, 0.25f } };
static constexpr float galNL[3] { 2.2347f, 0.213242f, 1.36752f };   // k (u|u|), L, n
static constexpr float galGh = -7.86607f;   // dB after the record stage
static const float galInDb[5] { -30.0f, -7.75642f, 0.0f, 4.89677f, 8.47206f };   // input dial 0, 2.5, 5, 7.5, 10
static const float galRateMs[6] { 179.0f, 173.0f, 150.0f, 120.0f, 92.0f, 69.0f };   // head 1 delay at dial 0,2,4,6,8,10
static constexpr float galHeadRatio[3] { 1.0f, 1.9037f, 2.6963f };
static const float galFbDb[11] { -120.0f, -37.2f, -23.2f, -15.7f, -9.6f, -5.2f, -1.6f, 0.8f, 2.9f, 8.3f, 9.8f };   // per repeat, intensity 0..10
static const unsigned char galModeHeads[12] { 1, 2, 4, 6, 1, 2, 4, 3, 6, 5, 7, 0 };   // bit0 h1, bit1 h2, bit2 h3; modes 1-11 + Rev only
static const bool galModeRev[12] { false, false, false, false, true, true, true, true, true, true, true, true };
// wow (fractional tape-speed deviation, sine parts at rate dial 5) per age New / Used / Old: {f Hz, amplitude}
static const float galWow[3][4][2] {
  { { 2.02f, 0.00311073f }, { 1.9f, 0.00261846f }, { 3.92f, 0.000282702f }, { 2.14f, 0.000617008f } },
  { { 2.02f, 0.00340838f }, { 1.9f, 0.00279219f }, { 3.92f, 0.000424052f }, { 4.04f, 0.000332667f } },
  { { 2.02f, 0.00335002f }, { 1.9f, 0.00286665f }, { 3.92f, 0.000550366f }, { 4.04f, 0.000417293f } },
};
static constexpr int galSpringLen = 120000;   // BinaryData galaxy_spring.bin [2][len] at 48 kHz (Rev Vol 5)
} // namespace sm

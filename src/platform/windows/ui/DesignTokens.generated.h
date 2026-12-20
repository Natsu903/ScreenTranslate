#pragma once

// AUTO-GENERATED FROM design/tokens.json -- DO NOT EDIT MANUALLY.
// Run: npm.cmd --prefix ui/web run gen:tokens

#include <cstdint>

namespace screentranslate::tokens {

struct ColorRgba {
  float r;
  float g;
  float b;
  float a;
  std::uint32_t argb;
};

struct ColorPalette {
  ColorRgba bgFallback;
  ColorRgba surfaceCard;
  ColorRgba surfaceRaised;
  ColorRgba surfaceSubtle;
  ColorRgba strokeSubtle;
  ColorRgba textPrimary;
  ColorRgba textSecondary;
  ColorRgba textTertiary;
  ColorRgba accent;
  ColorRgba accentHover;
  ColorRgba accentPressed;
  ColorRgba onAccent;
  ColorRgba success;
  ColorRgba warning;
  ColorRgba danger;
  ColorRgba ocrLowConfidence;
};

inline constexpr ColorPalette LightColors = {
    /* bgFallback */ {0.952941f, 0.956863f, 0.972549f, 1.0f, 0xFFF3F4F8u},
    /* surfaceCard */ {1.0f, 1.0f, 1.0f, 0.86f, 0xDBFFFFFFu},
    /* surfaceRaised */ {1.0f, 1.0f, 1.0f, 1.0f, 0xFFFFFFFFu},
    /* surfaceSubtle */ {0.058824f, 0.090196f, 0.164706f, 0.04f, 0x0A0F172Au},
    /* strokeSubtle */ {0.058824f, 0.090196f, 0.164706f, 0.08f, 0x140F172Au},
    /* textPrimary */ {0.082353f, 0.101961f, 0.156863f, 1.0f, 0xFF151A28u},
    /* textSecondary */ {0.352941f, 0.384314f, 0.458824f, 1.0f, 0xFF5A6275u},
    /* textTertiary */ {0.545098f, 0.576471f, 0.647059f, 1.0f, 0xFF8B93A5u},
    /* accent */ {0.356863f, 0.341176f, 0.909804f, 1.0f, 0xFF5B57E8u},
    /* accentHover */ {0.301961f, 0.286275f, 0.85098f, 1.0f, 0xFF4D49D9u},
    /* accentPressed */ {0.258824f, 0.243137f, 0.760784f, 1.0f, 0xFF423EC2u},
    /* onAccent */ {1.0f, 1.0f, 1.0f, 1.0f, 0xFFFFFFFFu},
    /* success */ {0.066667f, 0.639216f, 0.423529f, 1.0f, 0xFF11A36Cu},
    /* warning */ {0.847059f, 0.541176f, 0.0f, 1.0f, 0xFFD88A00u},
    /* danger */ {0.878431f, 0.27451f, 0.298039f, 1.0f, 0xFFE0464Cu},
    /* ocrLowConfidence */ {0.847059f, 0.541176f, 0.0f, 0.22f, 0x38D88A00u}
};

inline constexpr ColorPalette DarkColors = {
    /* bgFallback */ {0.090196f, 0.094118f, 0.113725f, 1.0f, 0xFF17181Du},
    /* surfaceCard */ {0.137255f, 0.145098f, 0.176471f, 0.82f, 0xD123252Du},
    /* surfaceRaised */ {0.164706f, 0.176471f, 0.211765f, 1.0f, 0xFF2A2D36u},
    /* surfaceSubtle */ {1.0f, 1.0f, 1.0f, 0.05f, 0x0DFFFFFFu},
    /* strokeSubtle */ {1.0f, 1.0f, 1.0f, 0.08f, 0x14FFFFFFu},
    /* textPrimary */ {0.92549f, 0.933333f, 0.956863f, 1.0f, 0xFFECEEF4u},
    /* textSecondary */ {0.647059f, 0.670588f, 0.72549f, 1.0f, 0xFFA5ABB9u},
    /* textTertiary */ {0.435294f, 0.462745f, 0.52549f, 1.0f, 0xFF6F7686u},
    /* accent */ {0.556863f, 0.545098f, 1.0f, 1.0f, 0xFF8E8BFFu},
    /* accentHover */ {0.631373f, 0.623529f, 1.0f, 1.0f, 0xFFA19FFFu},
    /* accentPressed */ {0.486275f, 0.47451f, 0.941176f, 1.0f, 0xFF7C79F0u},
    /* onAccent */ {0.054902f, 0.054902f, 0.101961f, 1.0f, 0xFF0E0E1Au},
    /* success */ {0.239216f, 0.835294f, 0.596078f, 1.0f, 0xFF3DD598u},
    /* warning */ {1.0f, 0.709804f, 0.278431f, 1.0f, 0xFFFFB547u},
    /* danger */ {1.0f, 0.419608f, 0.439216f, 1.0f, 0xFFFF6B70u},
    /* ocrLowConfidence */ {1.0f, 0.709804f, 0.278431f, 0.26f, 0x42FFB547u}
};

namespace fonts {
inline constexpr const wchar_t* kPrimarySans = L"Segoe UI Variable";
inline constexpr const wchar_t* kFallbackSans = L"Segoe UI";
inline constexpr const wchar_t* kChineseFallback = L"Microsoft YaHei UI";
inline constexpr const wchar_t* kJapaneseFallback = L"Yu Gothic UI";
inline constexpr const wchar_t* kIconPrimary = L"Segoe Fluent Icons";
inline constexpr const wchar_t* kIconFallback = L"Segoe MDL2 Assets";
}  // namespace fonts

struct TypeStyle {
  float sizeDip;
  float lineHeightDip;
  int weight;
};

namespace type_ramp {
inline constexpr TypeStyle caption = {12.0f, 16.0f, 400};
inline constexpr TypeStyle bodyS = {13.0f, 20.0f, 400};
inline constexpr TypeStyle body = {14.0f, 22.0f, 400};
inline constexpr TypeStyle reading = {16.0f, 28.0f, 400};
inline constexpr TypeStyle title = {20.0f, 28.0f, 600};
inline constexpr TypeStyle display = {28.0f, 36.0f, 600};
}  // namespace type_ramp

namespace spacing {
inline constexpr float s1 = 4.0f;
inline constexpr float s2 = 8.0f;
inline constexpr float s3 = 12.0f;
inline constexpr float s4 = 16.0f;
inline constexpr float s5 = 20.0f;
inline constexpr float s6 = 24.0f;
inline constexpr float s8 = 32.0f;
inline constexpr float s10 = 40.0f;
}  // namespace spacing

namespace radii {
inline constexpr float window = 8.0f;
inline constexpr float nativeCard = 8.0f;
inline constexpr float card = 12.0f;
inline constexpr float control = 8.0f;
inline constexpr float pill = 999.0f;
}  // namespace radii

namespace icons {
inline constexpr wchar_t swap = L'\uE8AB';
inline constexpr wchar_t screenshot = L'\uE722';
inline constexpr wchar_t settings = L'\uE713';
inline constexpr wchar_t copy = L'\uE8C8';
inline constexpr wchar_t check = L'\uE73E';
inline constexpr wchar_t clear = L'\uE894';
inline constexpr wchar_t translate = L'\uE8C1';
inline constexpr wchar_t stop = L'\uE71A';
inline constexpr wchar_t warning = L'\uE7BA';
inline constexpr wchar_t chevronDown = L'\uE70D';
inline constexpr wchar_t folder = L'\uE8B7';
inline constexpr wchar_t close = L'\uE8BB';
inline constexpr wchar_t back = L'\uE72B';
inline constexpr wchar_t arrowDown = L'\uE74B';
inline constexpr wchar_t info = L'\uE946';
inline constexpr wchar_t play = L'\uE768';
inline constexpr wchar_t pause = L'\uE769';
inline constexpr wchar_t pin = L'\uE718';
}  // namespace icons

struct CurveSpec {
  std::uint32_t durationMs;
  // Coefficients for IDCompositionAnimation::AddCubic(0.0, a0, a1, a2, a3)
  // Scaled by duration T in seconds: a1 = normA1 / T, a2 = normA2 / T^2, a3 = normA3 / T^3
  float a0;
  float a1;
  float a2;
  float a3;
  float cubicX1;
  float cubicY1;
  float cubicX2;
  float cubicY2;
};

namespace motion {
inline constexpr std::uint32_t kMinInterruptDurationMs = 60u;
inline constexpr std::uint32_t kReducedMotionMaxDurationMs = 100u;
inline constexpr CurveSpec cardEnter = {180u, 0.0f, 16.666667f, -92.592593f, 171.467764f, 0.333f, 1.0f, 0.667f, 1.0f};
inline constexpr CurveSpec cardExit = {130u, 0.0f, 0.0f, 0.0f, 455.166136f, 0.333f, 0.0f, 0.667f, 0.0f};
inline constexpr CurveSpec pageSwitch = {220u, 0.0f, 13.636364f, -61.983471f, 93.91435f, 0.333f, 1.0f, 0.667f, 1.0f};
inline constexpr CurveSpec toggleAndState = {150u, 0.0f, 0.0f, 133.333333f, -592.592593f, 0.333f, 0.0f, 0.667f, 1.0f};
inline constexpr CurveSpec buttonPress = {90u, 0.0f, 22.222222f, -123.45679f, 0.0f, 0.333f, 0.667f, 0.667f, 1.0f};
inline constexpr CurveSpec overlayEnter = {120u, 0.0f, 25.0f, -208.333333f, 578.703704f, 0.333f, 1.0f, 0.667f, 1.0f};
inline constexpr CurveSpec overlayExit = {90u, 0.0f, 0.0f, 0.0f, 1371.742112f, 0.333f, 0.0f, 0.667f, 0.0f};
inline constexpr CurveSpec streamChunk = {120u, 0.0f, 25.0f, -208.333333f, 578.703704f, 0.333f, 1.0f, 0.667f, 1.0f};
}  // namespace motion

}  // namespace screentranslate::tokens

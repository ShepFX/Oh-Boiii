#pragma once

// The client's name and links. Change them here rather than where they're used.
#define BRAND_NAME "Oh-Boiii"
#define BRAND_SHORT_NAME "OH-BOIII"
// Used for the exe and the folder in %LOCALAPPDATA%
#define BRAND_FILE_NAME "oh-boiii"
#define BRAND_URL "https://github.com/ShepFX/Oh-Boiii"
#define BRAND_ISSUES_URL BRAND_URL "/issues"

#define BRAND_WIDEN_IMPL(text) L##text
#define BRAND_WIDEN(text) BRAND_WIDEN_IMPL(text)
#define BRAND_NAME_W BRAND_WIDEN(BRAND_NAME)

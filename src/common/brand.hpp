#pragma once

// The client's name and links. Change them here rather than where they're used.
#define BRAND_NAME "Shep BO3"
#define BRAND_SHORT_NAME "SHEP"
// Used for the exe and the folder in %LOCALAPPDATA%
#define BRAND_FILE_NAME "shep-bo3"
#define BRAND_URL "https://github.com/ShepFX/shep-bo3"
#define BRAND_ISSUES_URL BRAND_URL "/issues"

#define BRAND_WIDEN_IMPL(text) L##text
#define BRAND_WIDEN(text) BRAND_WIDEN_IMPL(text)
#define BRAND_NAME_W BRAND_WIDEN(BRAND_NAME)

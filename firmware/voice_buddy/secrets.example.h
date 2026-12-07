#pragma once
// Copy this file to secrets.h (git-ignored) and fill in your own values. Never commit secrets.h.
// Or generate it from environment variables with: python3 gen_secrets.py
#define WIFI_SSID_S   "your-wifi-name"
#define WIFI_PASS_S   "your-wifi-password"
#define XAI_KEY_S     "your-xai-api-key"     // https://console.x.ai
// Optional: POST each voice session transcript to a webhook. Leave empty to disable.
#define SUMMARY_URL_S ""
#define SUMMARY_KEY_S ""

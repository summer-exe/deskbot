#!/usr/bin/env python3
# Writes secrets.h from env vars WITHOUT printing anything secret. Delete secrets.h after flashing.
import os, sys
def c(s): return s.replace('\\', '\\\\').replace('"', '\\"')
need = ('XAI_API_KEY', 'WIFI_SSID', 'WIFI_PASSWORD')  # SUMMARY_WEBHOOK_URL / SUMMARY_WEBHOOK_KEY are optional
miss = [k for k in need if not os.environ.get(k)]
if miss: sys.exit('missing env: ' + ','.join(miss))
p = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'secrets.h')
fd = os.open(p, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)
with os.fdopen(fd, 'w') as f:
    f.write('#pragma once\n// GENERATED - DO NOT COMMIT - delete after flashing\n')
    f.write('#define WIFI_SSID_S "%s"\n' % c(os.environ['WIFI_SSID']))
    f.write('#define WIFI_PASS_S "%s"\n' % c(os.environ['WIFI_PASSWORD']))
    f.write('#define XAI_KEY_S "%s"\n' % c(os.environ['XAI_API_KEY']))
    f.write('#define SUMMARY_URL_S "%s"\n' % c(os.environ.get('SUMMARY_WEBHOOK_URL', '')))
    f.write('#define SUMMARY_KEY_S "%s"\n' % c(os.environ.get('SUMMARY_WEBHOOK_KEY', '')))
print('secrets.h written (values not shown)')

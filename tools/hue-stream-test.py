#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Milestone 2 helper: start an entertainment area, stream a fixed dim colour for a few seconds with
build/huesync-dtls-test (Qt DTLS-PSK), stop, and put the lamps back as they were.
usage: hue-stream-test.py [area name] [seconds]   (credentials: ~/.config/huesync/bridge.json)"""
import json, os, ssl, subprocess, sys, urllib.request

cfg = json.load(open(os.path.expanduser('~/.config/huesync/bridge.json')))
ip, user, ckey = cfg['bridge_ip'], cfg['username'], cfg['clientkey']
ctx = ssl.create_default_context(); ctx.check_hostname = False; ctx.verify_mode = ssl.CERT_NONE  # TODO pin the Signify CA

def call(method, path, body=None, headers_out=False):
    req = urllib.request.Request(f'https://{ip}{path}', method=method,
                                 data=None if body is None else json.dumps(body).encode(),
                                 headers={'hue-application-key': user, 'Content-Type': 'application/json'})
    with urllib.request.urlopen(req, context=ctx, timeout=8) as r:
        return (r.headers, json.load(r)) if headers_out else json.load(r)

name = sys.argv[1] if len(sys.argv) > 1 else 'Bedroom Monitor'
secs = sys.argv[2] if len(sys.argv) > 2 else '3'
appid = call('GET', '/auth/v1', headers_out=True)[0]['hue-application-id']
area = next(a for a in call('GET', '/clip/v2/resource/entertainment_configuration')['data'] if a['metadata']['name'] == name)
lights = [call('GET', f"/clip/v2/resource/light/{svc['rid']}")['data'][0] for svc in area['light_services']]
print(f"area '{name}': {len(area['channels'])} channels, {len(lights)} lamps snapshotted")

def restore(l):
    body = {'on': l['on'], 'dimming': {'brightness': l['dimming']['brightness']}}
    if 'color' in l and l.get('color_temperature', {}).get('mirek') is None:
        body['color'] = {'xy': l['color']['xy']}
    elif l.get('color_temperature', {}).get('mirek') is not None:
        body['color_temperature'] = {'mirek': l['color_temperature']['mirek']}
    elif 'color' in l:
        body['color'] = {'xy': l['color']['xy']}
    call('PUT', f"/clip/v2/resource/light/{l['id']}", body)

started = False
try:
    call('PUT', f"/clip/v2/resource/entertainment_configuration/{area['id']}", {'action': 'start'}); started = True
    r = subprocess.run(['build/huesync-dtls-test', ip, appid, ckey, area['id'], str(len(area['channels'])),
                        '0', '8192', '8192', secs], capture_output=True, text=True, timeout=40,
                       env={**os.environ, 'QT_FORCE_STDERR_LOGGING': '1'})
    print(r.stdout.strip(), r.stderr.strip(), 'exit', r.returncode)
finally:
    if started:
        call('PUT', f"/clip/v2/resource/entertainment_configuration/{area['id']}", {'action': 'stop'})
    for l in lights:
        try: restore(l)
        except Exception as e: print('restore failed for a lamp:', type(e).__name__)
    print('stopped, lamps restored')

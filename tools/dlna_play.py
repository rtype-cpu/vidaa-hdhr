"""Sends a stream address to a DLNA renderer ("play to") and starts it: the way a phone app hands a
video to a TV. For testing what the TV's player does with an HDHomeRun channel given directly.

    python tools/dlna_play.py <renderer description URL> <stream URL> [title]
    python tools/dlna_play.py <renderer description URL> --stop

A checking tool, not part of a release.
"""
import html
import re
import sys
import urllib.parse
import urllib.request

desc_url = sys.argv[1]
desc = urllib.request.urlopen(desc_url, timeout=5).read().decode("utf-8", "replace")
m = re.search(r"AVTransport:1</serviceType>.*?<controlURL>([^<]+)", desc, re.S)
ctl = urllib.parse.urljoin(desc_url, m.group(1))


def call(action, args):
    body = ('<?xml version="1.0" encoding="utf-8"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
            's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><u:%s xmlns:u="urn:schemas-upnp-org:service:AVTransport:1">%s</u:%s></s:Body></s:Envelope>' % (
                action, "".join("<%s>%s</%s>" % (k, html.escape(v), k) for k, v in args), action))
    r = urllib.request.Request(ctl, body.encode(), {"Content-Type": 'text/xml; charset="utf-8"',
                                                    "SOAPACTION": '"urn:schemas-upnp-org:service:AVTransport:1#%s"' % action})
    try:
        x = urllib.request.urlopen(r, timeout=10)
        print(action, x.status)
    except urllib.error.HTTPError as e:
        print(action, e.code, e.read()[:300])


if sys.argv[2] == "--stop":
    call("Stop", [("InstanceID", "0")])
    sys.exit()
url = sys.argv[2]
title = sys.argv[3] if len(sys.argv) > 3 else "HDHomeRun channel"
pi = "http-get:*:video/mpeg:DLNA.ORG_PN=MPEG_TS_SD_EU_ISO;DLNA.ORG_FLAGS=8D100000000000000000000000000000"
meta = ('<DIDL-Lite xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/" xmlns:dc="http://purl.org/dc/elements/1.1/" '
        'xmlns:upnp="urn:schemas-upnp-org:metadata-1-0/upnp/"><item id="1" parentID="0" restricted="1"><dc:title>%s</dc:title>'
        '<upnp:class>object.item.videoItem.videoBroadcast</upnp:class><res protocolInfo="%s">%s</res></item></DIDL-Lite>' % (
            html.escape(title), pi, html.escape(url)))
call("SetAVTransportURI", [("InstanceID", "0"), ("CurrentURI", url), ("CurrentURIMetaData", meta)])
call("Play", [("InstanceID", "0"), ("Speed", "1")])

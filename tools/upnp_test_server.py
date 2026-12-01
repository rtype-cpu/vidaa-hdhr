"""A minimal UPnP/DLNA media server for one test: does the TV's broadcast service (tvmain, Loewe's DR+
multiroom client) pick up a stream offered this way, and treat it as a recording from another TV?

It announces itself on the home network (SSDP), describes itself as a MediaServer, and answers the
ContentDirectory Browse action with a few items, each pointing at an HDHomeRun channel. The items differ
only in their UPnP class and DLNA details, to see which, if any, the TV treats as a DR+ stream.

    python tools/upnp_test_server.py <this PC's address> <HDHomeRun address> <channel> [--loewe]

--loewe describes the server as a Loewe TV (manufacturer, model) in case the TV only trusts those.
Ctrl+C stops it (it says goodbye on the network first). A checking tool, not part of a release.
"""
import argparse
import email.utils
import html
import http.server
import socket
import socketserver
import struct
import sys
import threading
import time
import uuid

ap = argparse.ArgumentParser()
ap.add_argument("ip")
ap.add_argument("hdhr")
ap.add_argument("channel")
ap.add_argument("--loewe", action="store_true")
ap.add_argument("--port", type=int, default=8796)
a = ap.parse_args()

UDN = "uuid:" + str(uuid.uuid5(uuid.NAMESPACE_URL, "hdhr-upnp-test" + ("-loewe" if a.loewe else "")))
BASE = "http://%s:%d" % (a.ip, a.port)
SERVER = "Linux/4.19 UPnP/1.0 HDHRTest/0.1"
MAKER, MODEL = ("Loewe Technology", "bild 7") if a.loewe else ("HDHR Test", "Test Server")
NAME = "HDHR test (%s)" % ("Loewe" if a.loewe else "plain")
STREAM = "http://%s:5004/auto/v%s" % (a.hdhr, a.channel)
PN = "DLNA.ORG_PN=MPEG_TS_SD_EU_ISO;DLNA.ORG_OP=00;DLNA.ORG_CI=0;DLNA.ORG_FLAGS=8D100000000000000000000000000000"

# id, title, class, protocolInfo
ITEMS = [
    ("1", "Test 1 videoItem", "object.item.videoItem", "http-get:*:video/mpeg:" + PN),
    ("2", "Test 2 broadcast", "object.item.videoItem.videoBroadcast", "http-get:*:video/mpeg:" + PN),
    ("3", "Test 3 pvr", "object.item.folderItem.video.pvr", "http-get:*:video/mpeg:" + PN),
    ("4", "Test 4 vnd.dlna", "object.item.videoItem", "http-get:*:video/vnd.dlna.mpeg-tts:*"),
]

DESC = """<?xml version="1.0"?>
<root xmlns="urn:schemas-upnp-org:device-1-0" xmlns:dlna="urn:schemas-dlna-org:device-1-0">
<specVersion><major>1</major><minor>0</minor></specVersion>
<device>
<deviceType>urn:schemas-upnp-org:device:MediaServer:1</deviceType>
<friendlyName>%s</friendlyName>
<manufacturer>%s</manufacturer>
<modelName>%s</modelName>
<modelNumber>1</modelNumber>
<UDN>%s</UDN>
<dlna:X_DLNADOC>DMS-1.50</dlna:X_DLNADOC>
<serviceList>
<service><serviceType>urn:schemas-upnp-org:service:ContentDirectory:1</serviceType>
<serviceId>urn:upnp-org:serviceId:ContentDirectory</serviceId>
<SCPDURL>/cds.xml</SCPDURL><controlURL>/cds/control</controlURL><eventSubURL>/cds/event</eventSubURL></service>
<service><serviceType>urn:schemas-upnp-org:service:ConnectionManager:1</serviceType>
<serviceId>urn:upnp-org:serviceId:ConnectionManager</serviceId>
<SCPDURL>/cms.xml</SCPDURL><controlURL>/cms/control</controlURL><eventSubURL>/cms/event</eventSubURL></service>
</serviceList>
</device>
</root>""" % (NAME, MAKER, MODEL, UDN)


def scpd(actions):
    acts = "".join("<action><name>%s</name><argumentList>%s</argumentList></action>" % (n, "".join(
        "<argument><name>%s</name><direction>%s</direction><relatedStateVariable>%s</relatedStateVariable></argument>" % x
        for x in args)) for n, args in actions)
    vars_ = set(x[2] for _, args in actions for x in args)
    sv = "".join('<stateVariable sendEvents="no"><name>%s</name><dataType>%s</dataType></stateVariable>' % (
        v, "ui4" if v.startswith("A_ARG_TYPE_Count") or v.endswith("Index") or v.endswith("UpdateID") else "string") for v in sorted(vars_))
    return '<?xml version="1.0"?><scpd xmlns="urn:schemas-upnp-org:service-1-0"><specVersion><major>1</major><minor>0</minor></specVersion><actionList>%s</actionList><serviceStateTable>%s</serviceStateTable></scpd>' % (acts, sv)


CDS = scpd([
    ("Browse", [("ObjectID", "in", "A_ARG_TYPE_ObjectID"), ("BrowseFlag", "in", "A_ARG_TYPE_BrowseFlag"),
                ("Filter", "in", "A_ARG_TYPE_Filter"), ("StartingIndex", "in", "A_ARG_TYPE_Index"),
                ("RequestedCount", "in", "A_ARG_TYPE_Count"), ("SortCriteria", "in", "A_ARG_TYPE_SortCriteria"),
                ("Result", "out", "A_ARG_TYPE_Result"), ("NumberReturned", "out", "A_ARG_TYPE_Count"),
                ("TotalMatches", "out", "A_ARG_TYPE_Count"), ("UpdateID", "out", "A_ARG_TYPE_UpdateID")]),
    ("GetSystemUpdateID", [("Id", "out", "SystemUpdateID")]),
    ("GetSearchCapabilities", [("SearchCaps", "out", "SearchCapabilities")]),
    ("GetSortCapabilities", [("SortCaps", "out", "SortCapabilities")]),
])
CMS = scpd([
    ("GetProtocolInfo", [("Source", "out", "SourceProtocolInfo"), ("Sink", "out", "SinkProtocolInfo")]),
    ("GetCurrentConnectionIDs", [("ConnectionIDs", "out", "CurrentConnectionIDs")]),
])


def didl(objs):
    return ('<DIDL-Lite xmlns="urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/" xmlns:dc="http://purl.org/dc/elements/1.1/" '
            'xmlns:upnp="urn:schemas-upnp-org:metadata-1-0/upnp/" xmlns:dlna="urn:schemas-dlna-org:metadata-1-0/">%s</DIDL-Lite>' % "".join(objs))


def item_xml(i):
    oid, title, cls, pi = i
    return ('<item id="%s" parentID="0" restricted="1"><dc:title>%s</dc:title><upnp:class>%s</upnp:class>'
            '<upnp:channelName>HDHomeRun %s</upnp:channelName><res protocolInfo="%s">%s</res></item>' % (
                oid, html.escape(title), cls, a.channel, html.escape(pi), html.escape(STREAM)))


ROOT = '<container id="0" parentID="-1" restricted="1" childCount="%d"><dc:title>%s</dc:title><upnp:class>object.container.storageFolder</upnp:class></container>' % (len(ITEMS), NAME)


def log(*x):
    print(time.strftime("%H:%M:%S"), *x, flush=True)


def soap(body_name, args):
    return ('<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/" '
            's:encodingStyle="http://schemas.xmlsoap.org/soap/encoding/"><s:Body><u:%sResponse xmlns:u="urn:schemas-upnp-org:service:%s">%s</u:%sResponse></s:Body></s:Envelope>' % (
                body_name[0], body_name[1], "".join("<%s>%s</%s>" % (k, html.escape(str(v)), k) for k, v in args), body_name[0]))


def tag(body, name):
    i = body.find("<" + name)
    if i < 0:
        return ""
    i = body.find(">", i) + 1
    return body[i:body.find("</", i)]


class H(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *x):
        pass

    def send(self, code, body, ctype="text/xml; charset=\"utf-8\""):
        b = body.encode()
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(b)))
        self.send_header("Server", SERVER)
        self.end_headers()
        self.wfile.write(b)

    def do_GET(self):
        log("GET", self.path, "from", self.client_address[0], self.headers.get("User-Agent", ""))
        body = {"/desc.xml": DESC, "/cds.xml": CDS, "/cms.xml": CMS}.get(self.path)
        self.send(200, body) if body else self.send(404, "")

    def do_SUBSCRIBE(self):
        log("SUBSCRIBE", self.path, "from", self.client_address[0])
        self.send_response(200)
        self.send_header("SID", "uuid:" + str(uuid.uuid4()))
        self.send_header("TIMEOUT", "Second-1800")
        self.send_header("Content-Length", "0")
        self.end_headers()

    def do_UNSUBSCRIBE(self):
        self.do_SUBSCRIBE()

    def do_POST(self):
        n = int(self.headers.get("Content-Length", 0))
        body = self.rfile.read(n).decode("utf-8", "replace")
        action = self.headers.get("SOAPACTION", "").strip('"').split("#")[-1]
        log("POST", self.path, action, "from", self.client_address[0])
        if action == "Browse":
            oid, flag = tag(body, "ObjectID"), tag(body, "BrowseFlag")
            log("   Browse", repr(oid), flag, "filter", tag(body, "Filter")[:60])
            if flag == "BrowseMetadata":
                objs = [ROOT] if oid == "0" else [item_xml(i) for i in ITEMS if i[0] == oid]
                total = len(objs)
            else:
                objs = [item_xml(i) for i in ITEMS] if oid == "0" else []
                total = len(objs)
            self.send(200, soap(("Browse", "ContentDirectory:1"), [("Result", didl(objs)), ("NumberReturned", len(objs)),
                                                                    ("TotalMatches", total), ("UpdateID", 1)]))
        elif action == "GetSystemUpdateID":
            self.send(200, soap(("GetSystemUpdateID", "ContentDirectory:1"), [("Id", 1)]))
        elif action == "GetSearchCapabilities":
            self.send(200, soap(("GetSearchCapabilities", "ContentDirectory:1"), [("SearchCaps", "")]))
        elif action == "GetSortCapabilities":
            self.send(200, soap(("GetSortCapabilities", "ContentDirectory:1"), [("SortCaps", "")]))
        elif action == "GetProtocolInfo":
            self.send(200, soap(("GetProtocolInfo", "ConnectionManager:1"), [("Source", "http-get:*:video/mpeg:*"), ("Sink", "")]))
        elif action == "GetCurrentConnectionIDs":
            self.send(200, soap(("GetCurrentConnectionIDs", "ConnectionManager:1"), [("ConnectionIDs", "0")]))
        else:
            log("   (unknown action)", body[:300])
            self.send(500, "")


class TS(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True


TYPES = ["upnp:rootdevice", UDN, "urn:schemas-upnp-org:device:MediaServer:1",
         "urn:schemas-upnp-org:service:ContentDirectory:1", "urn:schemas-upnp-org:service:ConnectionManager:1"]


def usn(t):
    return UDN if t == UDN else UDN + "::" + t


def notify(sock, nts):
    for t in TYPES:
        m = ("NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nCACHE-CONTROL: max-age=1800\r\nLOCATION: %s/desc.xml\r\n"
             "NT: %s\r\nNTS: %s\r\nSERVER: %s\r\nUSN: %s\r\n\r\n" % (BASE, t, nts, SERVER, usn(t)))
        sock.sendto(m.encode(), ("239.255.255.250", 1900))


def ssdp():
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind(("", 1900))
    s.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, struct.pack("4s4s", socket.inet_aton("239.255.255.250"), socket.inet_aton(a.ip)))
    out = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    out.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(a.ip))
    out.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_TTL, 2)
    out.bind((a.ip, 0))

    def alive():
        while True:
            notify(out, "ssdp:alive")
            time.sleep(60)
    threading.Thread(target=alive, daemon=True).start()
    while True:
        data, src = s.recvfrom(4096)
        txt = data.decode("utf-8", "replace")
        if not txt.startswith("M-SEARCH"):
            continue
        st = ""
        for line in txt.split("\r\n"):
            if line.upper().startswith("ST:"):
                st = line[3:].strip()
        if st in ("ssdp:all",) + tuple(TYPES):
            log("M-SEARCH", st, "from", src[0])
            for t in (TYPES if st == "ssdp:all" else [st]):
                r = ("HTTP/1.1 200 OK\r\nCACHE-CONTROL: max-age=1800\r\nDATE: %s\r\nEXT:\r\nLOCATION: %s/desc.xml\r\nSERVER: %s\r\n"
                     "ST: %s\r\nUSN: %s\r\n\r\n" % (email.utils.formatdate(usegmt=True), BASE, SERVER, t, usn(t)))
                out.sendto(r.encode(), src)


srv = TS((a.ip, a.port), H)
threading.Thread(target=srv.serve_forever, daemon=True).start()
threading.Thread(target=ssdp, daemon=True).start()
log("serving", NAME, UDN, "at", BASE, "items point at", STREAM)
try:
    while True:
        time.sleep(1)
except KeyboardInterrupt:
    o = socket.socket(socket.AF_INET, socket.SOCK_DGRAM, socket.IPPROTO_UDP)
    o.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(a.ip))
    notify(o, "ssdp:byebye")
    log("said goodbye")

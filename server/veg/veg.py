"""Road traffic for the displays' traffic screen (server/compose.yaml,
service veg; main/road.c on the display).

Statens vegvesen's DATEX II publications need a user and password
(DATEX_USER, DATEX_PASSWORD in server/.env), which only this service
holds. It fetches them by itself:

    GetSituation                   traffic messages        every DELTA_S
    GetMeasuredWeatherData         road weather readings   every WEATHER_S
    GetCCTVSiteTable               the road cameras        every TABLE_S
    GetMeasurementWeatherSiteTable the road weather sites  every TABLE_S

The traffic messages come by delta pull: changeId=0 gives them all and,
in the X-Change-Id header, the id to ask with next time, which then gives
only the situations changed since, each whole. A situation is kept until
every record of it has ended, and all of them are fetched afresh every
FULL_S (or after a failed pull), in case one is taken away without an end.

and answers the displays, at /veg/ of the update site through nginx:

    GET /veg/kameraer?lat=..&lon=..
        The cameras nearest a place, for the setup page's camera choice:
        {"kameraer": [{"id", "navn", "veg", "km"}, ...]}, nearest first.
        Readable from any page (Access-Control-Allow-Origin), as the setup
        page is served by the display itself.
    GET /veg/sted?lat=..&lon=..&km=..&kamera=..
        What the screen shows for a place: the camera chosen (or the
        nearest), the road weather nearest it, and the traffic messages in
        force now within km of the place, nearest first (see answer()).
    GET /veg/bilde?id=..&w=..&h=..
        The camera's picture as a baseline JPEG of exactly w x h (at most
        800 x 480), cut to fill; fetched from Vegvesen at most once a
        minute per camera.

The data is open (NLOD), so nothing here is secret but the login; nginx
limits how often one sender may ask. What Vegvesen sends is treated as
data: texts are cut and lose control characters.
"""

import base64
import gzip
import http.server
import io
import json
import math
import os
import re
import socketserver
import threading
import time
import urllib.parse
import urllib.request
import xml.etree.ElementTree as ET
from datetime import datetime

from PIL import Image

PORT = 8080
DATEX = "https://datex-server-get-v3-1.atlas.vegvesen.no/datexapi/{}/pullsnapshotdata"
DELTA = "https://datex-server-get-v3-1.atlas.vegvesen.no/datexapi/GetSituation/pullDeltaData?changeId={}"
CHANGE_RE = re.compile(r"[0-9A-Za-z:._-]{1,100}")
IMAGE = "https://kamera.atlas.vegvesen.no/api/images/{}"
USER = os.environ.get("DATEX_USER", "")
PASSWORD = os.environ.get("DATEX_PASSWORD", "")
DELTA_S = 2 * 60       # changed traffic messages asked for this often
FULL_S = 6 * 3600      # all of them fetched afresh this often
HEALTH_STALE_S = 900   # /veg/helse fails when the messages are older than this
MESSAGES_S = 30        # the messages in force, worked out at most this often
WEATHER_S = 10 * 60
TABLE_S = 24 * 3600
RETRY_S = 60
IMAGE_S = 60           # a camera's picture is fetched again after this
IMAGE_QUICK_S = 4      # for its time in a /veg/sted reply: per connect or read
IMAGE_SIZES = {(448, 336), (224, 168)}  # the traffic screen's, the setup page's; each kept per camera
IMAGE_MAX = 4 << 20    # bytes of one picture from Vegvesen
IMAGE_CACHE = 64       # pictures kept
CAMERAS_LISTED = 40
MESSAGES_MAX = 12
KM_MAX = 200
WEATHER_NEAR_KM = 15   # the weather site nearest the camera, if this near
TRAVEL_S = 5 * 60      # travel times fetched this often (Vegvesen's are 5-minute periods)
TRAVEL_NEAR_KM = 20    # routes this near (and within the radius asked for) are listed
TRAVEL_MAX = 4         # entries, whole pairs only (the display keeps 4)
TRAVEL_OLD_S = 20 * 60 # a travel time older than this isn't shown
ROUTES_KM = 60         # routes listed for choosing (/veg/reiseruter) this near
ROUTES_LISTED = 80    # a city has many: 40 reach only 15 km in Oslo
TEXT_MAX = 400
PLACE_MAX = 200

ID_RE = re.compile(r"[0-9A-Za-z_-]{1,32}")
CTRL_RE = re.compile(r"[\x00-\x09\x0b-\x1f\x7f]")

# The kinds of message, in Norwegian, by DATEX record type.
KIND = {
    "MaintenanceWorks": "Vegarbeid",
    "ConstructionWorks": "Anleggsarbeid",
    "RoadOrCarriagewayOrLaneManagement": "Trafikkregulering",
    "GeneralNetworkManagement": "Trafikkregulering",
    "SpeedManagement": "Fartsgrense",
    "ReroutingManagement": "Omkjøring",
    "Accident": "Ulykke",
    "VehicleObstruction": "Kjøretøy i vegen",
    "AnimalPresenceObstruction": "Dyr i vegen",
    "InfrastructureDamageObstruction": "Skade på vegen",
    "EnvironmentalObstruction": "Hindring",
    "GeneralObstruction": "Hindring",
    "WeatherRelatedRoadConditions": "Føreforhold",
    "NonWeatherRelatedRoadConditions": "Føreforhold",
    "RoadsideAssistance": "Bilberging",
    "TransitInformation": "Kollektivtrafikk",
    "PoorEnvironmentConditions": "Vær",
    "AbnormalTraffic": "Kø",
}
# Lane management that is worth its own word.
LANES = {
    "roadClosed": "Stengt veg",
    "closedPermanentlyForTheWinter": "Vinterstengt",
    "intermittentShortTermClosures": "Stengt i perioder",
    "overnightClosures": "Stengt om natten",
    "laneClosures": "Felt stengt",
    "narrowLanes": "Smale felt",
    "contraflow": "Motgående trafikk i feltet",
    "lanesDeviated": "Felt lagt om",
    "weightRestrictionInOperation": "Vektbegrensning",
}
CLOSED = {"roadClosed", "closedPermanentlyForTheWinter", "intermittentShortTermClosures", "overnightClosures"}
SEVERITY = {"highest": 4, "high": 3, "medium": 2, "low": 1}
SURFACE = {
    "dry": "Tørr veg",
    "moist": "Fuktig veg",
    "wet": "Våt veg",
    "snow": "Snø på vegen",
    "slushOnRoad": "Slaps",
    "ice": "Is på vegen",
    "blackIce": "Svart is",
    "frost": "Rim",
    "streamingWater": "Vann på vegen",
}


def log(msg):
    print(time.strftime("%Y-%m-%d %H:%M:%S"), msg, flush=True)


def clean(text, cap):
    text = CTRL_RE.sub(" ", text or "").strip()
    text = re.sub(r"[ \t]+", " ", text)
    return text if len(text) <= cap else text[: cap - 1].rstrip() + "…"


def road_name(code):
    """'F168' -> 'Fv. 168', 'E6' -> 'E6', 'R4' -> 'Rv. 4'."""
    m = re.fullmatch(r"([EFRKP])\s*(\d+)", code or "")
    if not m:
        return clean(code, 16)
    return {"E": "E", "F": "Fv. ", "R": "Rv. ", "K": "Kv. ", "P": "Pv. "}[m.group(1)] + m.group(2)


def km_between(lat1, lon1, lat2, lon2):
    p1, p2 = math.radians(lat1), math.radians(lat2)
    a = math.sin((p2 - p1) / 2) ** 2 + math.cos(p1) * math.cos(p2) * math.sin(math.radians(lon2 - lon1) / 2) ** 2
    return 6371.0 * 2 * math.asin(min(1.0, math.sqrt(a)))


def when(text):
    """Epoch seconds of an ISO time, or None."""
    try:
        return int(datetime.fromisoformat(text.strip()).timestamp())
    except (ValueError, AttributeError):
        return None


def local(tag):
    return tag.rsplit("}", 1)[-1]


def child(el, *path):
    """The first descendant along `path` of local names, or None."""
    for name in path:
        if el is None:
            return None
        el = next((c for c in el if local(c.tag) == name), None)
    return el


def text_of(el, *path):
    el = child(el, *path)
    return el.text.strip() if el is not None and el.text else ""


def first(el, name):
    """The first descendant anywhere below `el` called `name`, or None."""
    for d in el.iter():
        if local(d.tag) == name:
            return d
    return None


def value_text(el):
    """The Norwegian text of a <values><value lang=..> holder."""
    if el is None:
        return ""
    vals = [v for v in el.iter() if local(v.tag) == "value"]
    for v in vals:
        if (v.get("lang") or "").startswith(("no", "nb")):
            return (v.text or "").strip()
    return (vals[0].text or "").strip() if vals else ""


def fetch_datex(name, url=None):
    """The body of a DATEX reply (and its headers with url=...)."""
    req = urllib.request.Request(
        url or DATEX.format(name),
        headers={
            "Authorization": "Basic " + base64.b64encode(f"{USER}:{PASSWORD}".encode()).decode(),
            "Accept-Encoding": "gzip",
            "User-Agent": "Vaertavla-veg/1",
        },
    )
    with urllib.request.urlopen(req, timeout=180) as r:
        data = r.read()
        if r.headers.get("Content-Encoding") == "gzip":
            data = gzip.decompress(data)
        return (data, r.headers) if url else data


def each(data, name):
    """Each element called `name` in the XML `data`, freed after use."""
    for _, el in ET.iterparse(io.BytesIO(data), events=("end",)):
        if local(el.tag) == name:
            yield el
            el.clear()


def point(el):
    lat, lon = first(el, "latitude"), first(el, "longitude")
    try:
        return float(lat.text), float(lon.text)
    except (AttributeError, TypeError, ValueError):
        return None


def parse_cameras(data):
    cams = {}
    for rec in each(data, "cctvCameraMetadataRecord"):
        cid = text_of(rec, "cctvCameraIdentification")
        pos = point(rec)
        if not ID_RE.fullmatch(cid) or pos is None:
            continue
        cams[cid] = {
            "id": cid,
            "navn": clean(value_text(child(rec, "cctvCameraSiteLocalDescription")), 60),
            "retning": clean(text_of(rec, "cctvCameraOrientationDescription"), 40),
            "veg": road_name(text_of(first(rec, "roadInformation"), "roadNumber") if first(rec, "roadInformation") is not None else ""),
            "lat": pos[0],
            "lon": pos[1],
        }
    return cams


def parse_weather_sites(data):
    sites = {}
    for rec in each(data, "measurementSite"):
        sid = rec.get("id") or ""
        pos = point(rec)
        if sid and pos is not None:
            sites[sid] = {"navn": clean(value_text(child(rec, "measurementSiteName")), 60), "lat": pos[0], "lon": pos[1]}
    return sites


def leaf(el, *path):
    """The number at the end of `path` of local names below `el`, or None."""
    e = child(el, *path)
    try:
        return float(e.text)
    except (AttributeError, TypeError, ValueError):
        return None


def parse_weather(data):
    """Per site: the readings the screen shows (missing ones left out)."""
    out = {}
    for sm in each(data, "siteMeasurements"):
        ref = child(sm, "measurementSiteReference")
        sid = ref.get("id") if ref is not None else None
        if not sid:
            continue
        w = {"tid": when(text_of(sm, "measurementTimeDefault", "timeValue"))}
        for pq in sm:
            if local(pq.tag) != "physicalQuantity":
                continue
            bd = child(pq, "physicalQuantity", "basicData")
            if bd is None:
                continue
            for part in bd:
                for m in part:
                    n = local(m.tag)
                    if n == "airTemperature":
                        v = leaf(m, "temperature")
                        if v is not None:
                            w["luft"] = v
                    elif n == "roadSurfaceTemperature" and "veg" not in w:
                        v = leaf(m, "temperature")
                        if v is not None:
                            w["veg"] = v
                    elif n == "windSpeed" and local(part.tag) == "wind":
                        v = leaf(m, "windSpeed")
                        if v is not None:
                            w["vind"] = v
                    elif n == "maximumWindSpeed":
                        v = leaf(m, "windSpeed")
                        if v is not None:
                            w["kast"] = max(w.get("kast", v), v)
                    elif n == "windDirectionBearing":
                        v = leaf(m, "directionBearing")
                        if v is not None:
                            w["retning"] = int(v) % 360
                    elif n == "relativeHumidity":
                        v = leaf(m, "percentage")
                        if v is not None:
                            w["fukt"] = round(v)
                    elif n == "minimumVisibilityDistance":
                        v = leaf(m, "integerMetreDistance")
                        if v is not None:
                            w["sikt"] = int(v)
                    elif n == "precipitationIntensity":
                        v = leaf(m, "millimetresPerHourIntensity")
                        if v is not None and 0 <= v < 50:  # a few sites give far more than any rain
                            w["nedbor"] = v
                    elif n == "friction" and "friksjon" not in w:
                        v = leaf(m, "friction")
                        if v is not None and 0 <= v <= 1:
                            w["friksjon"] = v
                if local(part.tag) == "weatherRelatedRoadConditionType" and "fore" not in w:
                    f = SURFACE.get((part.text or "").strip())
                    if f:
                        w["fore"] = f
        out[sid] = w
    return out


def validity_of(validity):
    """(overall start, overall end, [(period start, period end)]) of a
    record's <validity>, None for times not given; None if it has none."""
    spec = child(validity, "validityTimeSpecification") if validity is not None else None
    if spec is None:
        return None
    periods = [(when(text_of(p, "startOfPeriod")), when(text_of(p, "endOfPeriod")))
               for p in spec if local(p.tag) == "validPeriod"]
    return when(text_of(spec, "overallStartTime")), when(text_of(spec, "overallEndTime")), periods


def in_force(valid, now):
    """Whether a record's validity_of() covers `now`."""
    if valid is None:
        return True
    start, end, periods = valid
    if (start is not None and now < start) or (end is not None and now > end):
        return False
    return not periods or any((a is None or a <= now) and (b is None or now <= b) for a, b in periods)


def period_end(valid, now):
    """When what is in force at `now` ends: its period's end, else the
    overall end; None if not given."""
    if valid is None:
        return None
    for a, b in valid[2]:
        if (a is None or a <= now) and b is not None and now <= b:
            return b
    return valid[1]


def ended(sit, now):
    """Whether every record of a situation is over for good."""
    return all(r["valid"] is not None and r["valid"][1] is not None and r["valid"][1] < now for r in sit["records"])


def parse_situations(data):
    """(feed type, {situation id: situation}) of a GetSituation reply: each
    situation's records with what the screen needs and when they apply, so
    what is in force is worked out when asked (message_at)."""
    feed, out = "", {}
    for _, el in ET.iterparse(io.BytesIO(data), events=("end",)):
        name = local(el.tag)
        if name == "feedType":
            feed = (el.text or "").strip()
        if name != "situation":
            continue
        sit = {"severity": SEVERITY.get(text_of(el, "overallSeverity"), 0), "records": []}
        for rec in el:
            if local(rec.tag) != "situationRecord":
                continue
            rtype = (rec.get("{http://www.w3.org/2001/XMLSchema-instance}type") or "").split(":")[-1]
            lane = text_of(rec, "roadOrCarriagewayOrLaneManagementType")
            r = {"kind": LANES.get(lane) or KIND.get(rtype, "Trafikkmelding"), "closed": lane in CLOSED,
                 "severity": SEVERITY.get(text_of(rec, "severity"), 0), "points": [], "texts": [],
                 "place": "", "road": "", "valid": validity_of(child(rec, "validity")),
                 "suspended": text_of(rec, "validity", "validityStatus") == "suspended"}
            for c in rec.iter():
                n = local(c.tag)
                if n == "coordinatesForDisplay" or n == "pointCoordinates":
                    p = point(c)
                    if p:
                        r["points"].append(p)
                elif n == "comment":
                    t = value_text(c).replace("|", " ")
                    if t and t not in r["texts"]:
                        r["texts"].append(t)
                elif n == "locationDescription" and not r["place"]:
                    r["place"] = value_text(c)
                elif n == "roadNumber" and not r["road"]:
                    r["road"] = c.text or ""
            sit["records"].append(r)
        if el.get("id"):
            out[el.get("id")] = sit
        el.clear()
    return feed, out


def message_at(sit, now):
    """What the screen lists for a situation at `now`, with every point it
    has (for the distance); None if nothing of it is in force."""
    recs = [r for r in sit["records"] if not r.get("suspended") and in_force(r["valid"], now)]
    points = [p for r in recs for p in r["points"]]
    if not recs or not points:
        return None
    kinds = [r["kind"] for r in recs]
    texts = []
    for r in recs:
        texts += [t for t in r["texts"] if t not in texts]
    place = next((r["place"] for r in recs if r["place"]), "")
    road = next((r["road"] for r in recs if r["road"]), "")
    ends = [e for e in (period_end(r["valid"], now) for r in recs) if e]
    # The most telling kind: a closure before roadworks before the rest.
    kind = next((k for k in kinds if k in LANES.values() and k.startswith(("Stengt", "Vinter"))), None) or \
        next((k for k in kinds if k not in ("Trafikkregulering", "Fartsgrense")), kinds[0])
    text = " ".join(texts)
    # "Vegarbeid, vegen er stengt." under "Vegarbeid" says it twice.
    for k in set(kinds) | {kind}:
        m = re.match(re.escape(k) + r"\s*[.,]\s*", text, re.I)
        if m:
            text = text[m.end():]
            text = text[:1].upper() + text[1:]
            break
    return {
        "type": kind,
        "veg": road_name(road),
        "sted": clean(place, PLACE_MAX),
        "tekst": clean(text, TEXT_MAX),
        "alvor": max([sit["severity"]] + [r["severity"] for r in recs]),
        "stengt": any(r["closed"] for r in recs),
        "til": min(ends) if ends else None,
        "punkter": points,
    }


class Data:
    """What was fetched last; replaced whole, so readers need no lock."""
    routes = {}         # travel-time route id -> {"navn", "punkter"}
    travel = {}         # route id -> {"s", "fri", "status", "t"}
    cameras = {}
    sites = {}
    weather = {}
    situations = {}     # situation id -> parse_situations()'s
    situations_at = 0   # when they were last brought up to date
    messages = (0, [])  # (when, message_at() of each in force then)


def refresher(name, every, apply):
    """Fetch `name` every `every` seconds (RETRY_S after a failure)."""
    def run():
        while True:
            try:
                t0 = time.time()
                data = fetch_datex(name)
                n = apply(data)
                log(f"{name}: {n} in {time.time() - t0:.1f} s ({len(data) >> 10} KB)")
                wait = every
            except Exception as e:  # noqa: BLE001 - keep trying
                log(f"{name} failed: {e!r}")
                wait = RETRY_S
            time.sleep(wait)
    threading.Thread(target=run, daemon=True, name=name).start()


def utm33_latlon(e, n):
    """(lat, lon) of an EPSG:32633 point (WGS 84 / UTM zone 33N), by the
    series of Snyder's "Map projections" (to well under a metre here)."""
    a, f, k0 = 6378137.0, 1 / 298.257223563, 0.9996
    e2 = f * (2 - f)
    ep2 = e2 / (1 - e2)
    x, y = e - 500000.0, n
    m = y / k0
    mu = m / (a * (1 - e2 / 4 - 3 * e2 ** 2 / 64 - 5 * e2 ** 3 / 256))
    e1 = (1 - math.sqrt(1 - e2)) / (1 + math.sqrt(1 - e2))
    p1 = (mu + (3 * e1 / 2 - 27 * e1 ** 3 / 32) * math.sin(2 * mu) + (21 * e1 ** 2 / 16 - 55 * e1 ** 4 / 32)
          * math.sin(4 * mu) + (151 * e1 ** 3 / 96) * math.sin(6 * mu) + (1097 * e1 ** 4 / 512) * math.sin(8 * mu))
    c1 = ep2 * math.cos(p1) ** 2
    t1 = math.tan(p1) ** 2
    n1 = a / math.sqrt(1 - e2 * math.sin(p1) ** 2)
    r1 = a * (1 - e2) / (1 - e2 * math.sin(p1) ** 2) ** 1.5
    d = x / (n1 * k0)
    lat = p1 - (n1 * math.tan(p1) / r1) * (d ** 2 / 2 - (5 + 3 * t1 + 10 * c1 - 4 * c1 ** 2 - 9 * ep2) * d ** 4 / 24
                                           + (61 + 90 * t1 + 298 * c1 + 45 * t1 ** 2 - 252 * ep2 - 3 * c1 ** 2)
                                           * d ** 6 / 720)
    lon = (d - (1 + 2 * t1 + c1) * d ** 3 / 6 + (5 - 2 * c1 + 28 * t1 - 3 * c1 ** 2 + 8 * ep2 + 24 * t1 ** 2)
           * d ** 5 / 120) / math.cos(p1)
    return math.degrees(lat), 15.0 + math.degrees(lon)


def parse_routes(data):
    """{route id: {"navn", "punkter"}} of GetPredefinedTravelTimeLocations:
    each route's name ("Grefsen - Bjerke") and up to 40 points along it."""
    out = {}
    for _, el in ET.iterparse(io.BytesIO(data), events=("end",)):
        if local(el.tag) != "predefinedLocationReference" or not el.get("id"):
            continue
        name = value_text(child(el, "predefinedLocationName"))
        pos = first(el, "posList")
        try:
            nums = [float(v) for v in (pos.text or "").split()] if pos is not None else []
        except ValueError:
            nums = []
        pts = [utm33_latlon(nums[i], nums[i + 1]) for i in range(0, len(nums) - 1, 2)]
        if name and pts:
            step = max(1, len(pts) // 40)
            out[el.get("id")] = {"navn": name, "punkter": pts[::step] + [pts[-1]]}
        el.clear()
    return out


def parse_travel(data):
    """{route id: {"s": travel time, "fri": free-flow time (s), "status",
    "t": end of the period measured}} of GetTravelTimeData."""
    out = {}
    for _, el in ET.iterparse(io.BytesIO(data), events=("end",)):
        if local(el.tag) != "physicalQuantity":
            continue
        ref = first(el, "predefinedLocationReference")
        rid = ref.get("id") if ref is not None else None
        if rid:
            r = out.setdefault(rid, {})
            tt, ff = first(el, "travelTime"), first(el, "freeFlowTravelTime")
            try:
                if tt is not None:
                    r["s"] = float(text_of(tt, "duration"))
                if ff is not None:
                    r["fri"] = float(text_of(ff, "duration"))
            except ValueError:
                pass
            status = first(el, "trafficStatusValue")
            if status is not None and status.text:
                r["status"] = status.text.strip()
            end = first(el, "endOfPeriod")
            if end is not None:
                r["t"] = when(end.text or "")
        el.clear()
    return {k: v for k, v in out.items() if "s" in v}


def set_routes(data):
    Data.routes = parse_routes(data)
    return len(Data.routes)


def set_travel(data):
    Data.travel = parse_travel(data)
    return len(Data.travel)


def travel_entry(rid, d, now):
    """Route rid's travel time as the display gets it, None if not fresh."""
    r, t = Data.routes.get(rid), Data.travel.get(rid)
    if not r or not t or not t.get("t") or now - t["t"] > TRAVEL_OLD_S:
        return None
    return {"navn": r["navn"], "min": round(t["s"] / 60), "normal_min": round(t.get("fri", t["s"]) / 60),
            "status": t.get("status", ""), "km": d}


def pair_of(name):
    """The same key for a route and its way back."""
    parts = name.split(" - ")
    return " - ".join(min(parts, parts[::-1]))


def routes_near(lat, lon, km=ROUTES_KM, n=ROUTES_LISTED):
    """The routes within km of (lat, lon) to choose from on the setup page,
    nearest first and a route's two ways together: id, name, km. Only
    routes Vegvesen measures (some are listed but never timed)."""
    near = []
    for rid, r in Data.routes.items():
        if rid not in Data.travel:
            continue
        d = round(min(km_between(lat, lon, p[0], p[1]) for p in r["punkter"]), 1)
        if d <= km:
            near.append((d, pair_of(r["navn"]), r["navn"], rid))
    pair_km = {}
    for d, pair, _, _ in near:
        pair_km[pair] = min(d, pair_km.get(pair, d))
    near.sort(key=lambda x: (pair_km[x[1]], x[1], x[2]))
    if len(near) > n:
        # Whole pairs only: not one way of the last without the other.
        while n > 0 and near[n - 1][1] == near[n][1]:
            n -= 1
    return [{"id": rid, "navn": name, "km": d} for d, _, name, rid in near[:n]]


def travel_chosen(lat, lon, ids, now=None):
    """The travel times of the routes chosen (ids), in that order but a
    route's two ways together, at most TRAVEL_MAX; ones without a fresh
    time are left out."""
    now = now or time.time()
    got = []
    for rid in dict.fromkeys(ids):
        r = Data.routes.get(rid)
        if r:
            d = round(min(km_between(lat, lon, p[0], p[1]) for p in r["punkter"]), 1)
            e = travel_entry(rid, d, now)
            if e:
                got.append(e)
    order = list(dict.fromkeys(pair_of(e["navn"]) for e in got))
    got.sort(key=lambda e: order.index(pair_of(e["navn"])))
    return got[:TRAVEL_MAX]


def travel_near(lat, lon, km, now=None):
    """The travel times of the routes nearest (lat, lon), within km and
    TRAVEL_NEAR_KM, nearest first (a route's two ways together): name,
    minutes now and at free flow, Vegvesen's status, and km."""
    now = now or time.time()
    near = []
    for rid, r in Data.routes.items():
        t = Data.travel.get(rid)
        if not t or not t.get("t") or now - t["t"] > TRAVEL_OLD_S:
            continue
        d = min(km_between(lat, lon, p[0], p[1]) for p in r["punkter"])
        if d <= min(km, TRAVEL_NEAR_KM):
            pair = pair_of(r["navn"])
            near.append((round(d, 1), pair, r["navn"], t))
    # A route's two ways side by side, at the nearer one's distance.
    pair_km = {}
    for d, pair, _, _ in near:
        pair_km[pair] = min(d, pair_km.get(pair, d))
    near.sort(key=lambda x: (pair_km[x[1]], x[1], x[2]))
    out, taken = [], []
    for d, pair, n, t in near:
        if pair not in taken:
            group = [x for x in near if x[1] == pair]
            if len(out) + len(group) > TRAVEL_MAX:
                break  # not half a pair
            taken.append(pair)
            out += [{"navn": gn, "min": round(gt["s"] / 60), "normal_min": round(gt.get("fri", gt["s"]) / 60),
                     "status": gt.get("status", ""), "km": gd} for gd, _, gn, gt in group]
    return out


def set_cameras(data):
    Data.cameras = parse_cameras(data)
    return len(Data.cameras)


def set_sites(data):
    Data.sites = parse_weather_sites(data)
    return len(Data.sites)


def set_weather(data):
    Data.weather = parse_weather(data)
    return len(Data.weather)


def merge_situations(old, got, full, now):
    """The situations after a pull: `got` alone if it was all of them, else
    `old` with `got`'s changed ones; those over for good left out."""
    sits = dict(got) if full else {**old, **got}
    return {k: v for k, v in sits.items() if not ended(v, now)}


def situation_poller():
    """Keep Data.situations up to date by delta pull (see the top)."""
    change, full_at = "0", 0.0
    while True:
        wait = DELTA_S
        try:
            if time.time() - full_at > FULL_S:
                change = "0"
            t0 = time.time()
            data, headers = fetch_datex("GetSituation", DELTA.format(urllib.parse.quote(change, safe=":")))
            feed, got = parse_situations(data)
            now = time.time()
            full = change == "0" or feed == "FULL"
            if full:
                full_at = now
            sits = merge_situations(Data.situations, got, full, now)
            Data.situations, Data.situations_at = sits, int(now)
            nxt = (headers.get("X-Change-Id") or "").strip()
            log(f"GetSituation {feed or '?'} from {change[-12:]}: {len(got)} changed, {len(sits)} kept, "
                f"in {now - t0:.1f} s ({len(data) >> 10} KB)")
            change = nxt if CHANGE_RE.fullmatch(nxt) else "0"
        except Exception as e:  # noqa: BLE001 - keep trying, all afresh
            log(f"GetSituation from {change[-12:]} failed: {e!r}")
            change, wait = "0", RETRY_S
        time.sleep(wait)


# Pictures: (id) -> (fetched at, JPEG bytes, taken at); (id, w, h) -> made JPEG.
_images = {}
_made = {}
_image_lock = threading.Lock()


def taken_at(jpeg, headers):
    """When the picture was taken: its Exif time (local), else Last-Modified."""
    try:
        exif = Image.open(io.BytesIO(jpeg)).getexif()
        t = exif.get(306)  # DateTime
        if t:
            return int(datetime.strptime(t, "%Y:%m:%d %H:%M:%S").timestamp())
    except Exception:  # noqa: BLE001
        pass
    lm = headers.get("Last-Modified")
    if lm:
        try:
            from email.utils import parsedate_to_datetime
            return int(parsedate_to_datetime(lm).timestamp())
        except (TypeError, ValueError):
            pass
    return None


def camera_image(cid, timeout=20):
    """(JPEG, taken at) of camera `cid`, fetched at most every IMAGE_S."""
    with _image_lock:
        got = _images.get(cid)
        if got and time.time() - got[0] < IMAGE_S:
            return got[1], got[2]
    req = urllib.request.Request(IMAGE.format(cid), headers={"User-Agent": "Vaertavla-veg/1"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        jpeg = r.read(IMAGE_MAX + 1)
        if len(jpeg) > IMAGE_MAX:
            raise ValueError("picture too large")
        taken = taken_at(jpeg, r.headers)
    with _image_lock:
        gone = [cid] if cid in _images else []  # its made pictures are of the old one
        if not gone and len(_images) >= IMAGE_CACHE:
            gone = [min(_images, key=lambda k: _images[k][0])]
            del _images[gone[0]]
        for k in [k for k in _made if k[0] in gone]:
            del _made[k]
        _images[cid] = (time.time(), jpeg, taken)
    return jpeg, taken


def made_image(cid, w, h):
    jpeg, taken = camera_image(cid)
    key = (cid, w, h)
    with _image_lock:
        got = _made.get(key)
        if got and got[0] is jpeg:
            return got[1], taken
    im = Image.open(io.BytesIO(jpeg))
    im.draft("RGB", (w, h))
    im = im.convert("RGB")
    # Cut to the box's shape around the middle, then scale.
    sw, sh = im.size
    if sw * h > sh * w:
        nw = sh * w // h
        im = im.crop(((sw - nw) // 2, 0, (sw - nw) // 2 + nw, sh))
    else:
        nh = sw * h // w
        im = im.crop((0, (sh - nh) // 2, sw, (sh - nh) // 2 + nh))
    im = im.resize((w, h), Image.LANCZOS)
    out = io.BytesIO()
    im.save(out, "JPEG", quality=82, optimize=True, progressive=False)
    body = out.getvalue()
    with _image_lock:
        _made[key] = (jpeg, body)
    return body, taken


def nearest_cameras(lat, lon, n):
    cams = sorted(Data.cameras.values(), key=lambda c: km_between(lat, lon, c["lat"], c["lon"]))[:n]
    return [{"id": c["id"], "navn": c["navn"], "retning": c["retning"], "veg": c["veg"],
             "km": round(km_between(lat, lon, c["lat"], c["lon"]), 1)} for c in cams]


def weather_near(lat, lon, km_max):
    best = None
    for sid, s in Data.sites.items():
        if sid not in Data.weather:
            continue
        d = km_between(lat, lon, s["lat"], s["lon"])
        if d <= km_max and (best is None or d < best[0]):
            best = (d, sid, s)
    if best is None:
        return None
    w = dict(Data.weather[best[1]])
    w["navn"] = best[2]["navn"]
    w["km"] = round(best[0], 1)
    return {k: v for k, v in w.items() if v is not None}


def messages_now():
    """The messages in force now, worked out again at most every MESSAGES_S."""
    at, msgs = Data.messages
    now = time.time()
    # Not an empty list kept from before the first pull came in.
    if now - at > MESSAGES_S or (not msgs and Data.situations):
        msgs = [m for m in (message_at(s, now) for s in Data.situations.values()) if m]
        Data.messages = (now, msgs)
    return msgs


def answer(lat, lon, km, cam_id, route_ids=()):
    cam = Data.cameras.get(cam_id) if cam_id else None
    if cam is None:
        near = nearest_cameras(lat, lon, 1)
        cam = Data.cameras.get(near[0]["id"]) if near else None
    out = {"tid": int(time.time())}
    if cam is not None:
        out["kamera"] = {"id": cam["id"], "navn": cam["navn"], "retning": cam["retning"], "veg": cam["veg"],
                         "km": round(km_between(lat, lon, cam["lat"], cam["lon"]), 1)}
        # Only a short wait for the camera: the display gives the whole reply
        # 20 s. Failing that, the time of the picture last fetched.
        try:
            out["kamera"]["tatt"] = camera_image(cam["id"], timeout=IMAGE_QUICK_S)[1]
        except Exception as e:  # noqa: BLE001 - the rest is still worth showing
            log(f"camera {cam['id']}: {e!r}")
            with _image_lock:
                got = _images.get(cam["id"])
            if got and got[2]:
                out["kamera"]["tatt"] = got[2]
        w = weather_near(cam["lat"], cam["lon"], WEATHER_NEAR_KM)
    else:
        w = None
    w = w or weather_near(lat, lon, km)
    if w:
        out["vaer"] = w
    msgs = []
    for s in messages_now():
        d = min(km_between(lat, lon, p[0], p[1]) for p in s["punkter"])
        if d <= km:
            m = {k: v for k, v in s.items() if k != "punkter" and v not in (None, "")}
            m["km"] = round(d, 1)
            msgs.append(m)
    msgs.sort(key=lambda m: m["km"])
    out["antall"] = len(msgs)
    out["meldinger"] = msgs[:MESSAGES_MAX]
    out["meldinger_tid"] = Data.situations_at
    # The routes chosen; none of them timed now (or renumbered by
    # Vegvesen), the nearest rather than none.
    travel = (travel_chosen(lat, lon, route_ids) if route_ids else []) or travel_near(lat, lon, km)
    if travel:
        out["reisetider"] = travel
    return out


def number(q, name, lo, hi, default=None):
    try:
        v = float(q.get(name, [""])[0])
    except ValueError:
        return default
    return v if math.isfinite(v) and lo <= v <= hi else default


class Handler(http.server.BaseHTTPRequestHandler):
    server_version = "veg"
    sys_version = ""

    def log_message(self, *a):
        pass

    def send(self, code, body, ctype, extra=()):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        for k, v in extra:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def json(self, code, obj, extra=()):
        body = json.dumps(obj, ensure_ascii=False, separators=(",", ":")).encode()
        self.send(code, body, "application/json; charset=utf-8", (("Cache-Control", "no-store"),) + tuple(extra))

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        q = urllib.parse.parse_qs(url.query)
        if url.path == "/veg/helse":
            # For Docker's health check: answering, and the messages pulled
            # lately (a stuck or failing poller shows here).
            age = int(time.time()) - Data.situations_at if Data.situations_at else None
            ok = age is not None and age <= HEALTH_STALE_S
            return self.json(200 if ok else 503, {"ok": ok, "meldinger_alder_s": age,
                                                  "kameraer": len(Data.cameras)})
        lat, lon = number(q, "lat", 50, 82), number(q, "lon", -10, 40)
        if url.path == "/veg/kameraer":
            if lat is None or lon is None:
                return self.json(400, {"feil": "lat og lon mangler"})
            if not Data.cameras:
                return self.json(503, {"feil": "kameralisten er ikke hentet ennå"})
            return self.json(200, {"kameraer": nearest_cameras(lat, lon, CAMERAS_LISTED)},
                             (("Access-Control-Allow-Origin", "*"),))
        if url.path == "/veg/reiseruter":
            if lat is None or lon is None:
                return self.json(400, {"feil": "lat og lon mangler"})
            if not Data.routes or not Data.travel:
                return self.json(503, {"feil": "rutelisten er ikke hentet ennå"})
            return self.json(200, {"ruter": routes_near(lat, lon)}, (("Access-Control-Allow-Origin", "*"),))
        if url.path == "/veg/sted":
            if lat is None or lon is None:
                return self.json(400, {"feil": "lat og lon mangler"})
            if not Data.cameras and not Data.situations:
                return self.json(503, {"feil": "ikke hentet ennå"})
            km = number(q, "km", 1, KM_MAX, 30)
            cam = q.get("kamera", [""])[0]
            # The travel-time routes chosen ("ruter=id,id"), else the nearest.
            ids = [r for r in q.get("ruter", [""])[0].split(",") if ID_RE.fullmatch(r)][:TRAVEL_MAX]
            return self.json(200, answer(lat, lon, km, cam if ID_RE.fullmatch(cam) else "", ids))
        if url.path == "/veg/bilde":
            cid = q.get("id", [""])[0]
            w, h = number(q, "w", 16, 800), number(q, "h", 16, 480)
            if not ID_RE.fullmatch(cid) or cid not in Data.cameras or (w, h) not in IMAGE_SIZES:
                return self.json(400, {"feil": "ukjent kamera eller størrelse"})
            try:
                body, taken = made_image(cid, int(w), int(h))
            except Exception as e:  # noqa: BLE001
                log(f"picture {cid}: {e!r}")
                return self.json(502, {"feil": "fikk ikke bildet"})
            extra = [("Cache-Control", "no-store")]
            if taken:
                extra.append(("X-Tatt", str(taken)))
            return self.send(200, body, "image/jpeg", extra)
        self.json(404, {"feil": "not found"})


class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


if __name__ == "__main__":
    if not USER or not PASSWORD:
        log("DATEX_USER and DATEX_PASSWORD are not set: nothing will be fetched")
    else:
        refresher("GetCCTVSiteTable", TABLE_S, set_cameras)
        refresher("GetMeasurementWeatherSiteTable", TABLE_S, set_sites)
        refresher("GetMeasuredWeatherData", WEATHER_S, set_weather)
        refresher("GetPredefinedTravelTimeLocations", TABLE_S, set_routes)
        refresher("GetTravelTimeData", TRAVEL_S, set_travel)
        threading.Thread(target=situation_poller, daemon=True, name="GetSituation").start()
    log(f"port {PORT}")
    Server(("", PORT), Handler).serve_forever()

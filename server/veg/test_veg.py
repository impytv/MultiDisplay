"""Tests for veg.py, on made-up DATEX replies. Run in the container, where
Pillow is:

    docker exec -w /app multidisplay-veg python -m unittest -v test_veg
"""

import io
import math
import json
import threading
import time
import unittest
import urllib.error
import urllib.request
from unittest import mock

from PIL import Image

import veg

NS = ('xmlns="http://datex2.eu/schema/3/messageContainer" '
      'xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance"')
T0 = 1_800_000_000  # a fixed "now"


def iso(t):
    return time.strftime("%Y-%m-%dT%H:%M:%S+00:00", time.gmtime(t))


def record(rtype="MaintenanceWorks", lane="", start=None, end=None, periods=(), status="definedByValidityTimeSpec",
           lat=59.91, lon=10.75, comment="Vegarbeid. Kø må påregnes.", severity="medium"):
    spec = ""
    if start is not None:
        spec += f"<overallStartTime>{iso(start)}</overallStartTime>"
    if end is not None:
        spec += f"<overallEndTime>{iso(end)}</overallEndTime>"
    for a, b in periods:
        spec += f"<validPeriod><startOfPeriod>{iso(a)}</startOfPeriod><endOfPeriod>{iso(b)}</endOfPeriod></validPeriod>"
    lane_el = f"<roadOrCarriagewayOrLaneManagementType>{lane}</roadOrCarriagewayOrLaneManagementType>" if lane else ""
    return (f'<situationRecord xsi:type="sit:{rtype}"><severity>{severity}</severity>'
            f"<validity><validityStatus>{status}</validityStatus>"
            f"<validityTimeSpecification>{spec}</validityTimeSpecification></validity>"
            f"<comment><values><value lang='no'>{comment}</value></values></comment>"
            f"<locationReference><pointCoordinates><latitude>{lat}</latitude><longitude>{lon}</longitude>"
            f"</pointCoordinates></locationReference>{lane_el}</situationRecord>")


def reply(situations, feed="FULL"):
    body = "".join(f'<situation id="{sid}"><overallSeverity>low</overallSeverity>{recs}</situation>'
                   for sid, recs in situations.items())
    return f"<messageContainer {NS}><feedType>{feed}</feedType>{body}</messageContainer>".encode()


def messages(situations, now=T0):
    return [m for m in (veg.message_at(s, now) for s in situations.values()) if m]


class Situations(unittest.TestCase):
    def test_parse(self):
        feed, sits = veg.parse_situations(reply({"a": record(start=T0 - 60, end=T0 + 3600)}))
        self.assertEqual(feed, "FULL")
        m = messages(sits)
        self.assertEqual(len(m), 1)
        self.assertEqual(m[0]["type"], "Vegarbeid")
        self.assertEqual(m[0]["tekst"], "Kø må påregnes.")  # "Vegarbeid." not said twice
        self.assertFalse(m[0]["stengt"])
        self.assertEqual(m[0]["til"], T0 + 3600)
        self.assertEqual(m[0]["punkter"], [(59.91, 10.75)])

    def test_closed(self):
        _, sits = veg.parse_situations(reply({"a": record(rtype="RoadOrCarriagewayOrLaneManagement",
                                                          lane="roadClosed", comment="Stengt.")}))
        m = messages(sits)
        self.assertEqual(m[0]["type"], "Stengt veg")
        self.assertTrue(m[0]["stengt"])

    def test_in_force(self):
        _, sits = veg.parse_situations(reply({
            "later": record(start=T0 + 60),
            "over": record(start=T0 - 7200, end=T0 - 60),
            "now": record(start=T0 - 60, end=T0 + 60),
            "night": record(start=T0 - 86400, end=T0 + 86400, periods=[(T0 + 3600, T0 + 7200)]),
            "period": record(start=T0 - 86400, end=T0 + 86400, periods=[(T0 - 60, T0 + 60)]),
        }))
        got = {sid for sid, s in sits.items() if veg.message_at(s, T0)}
        self.assertEqual(got, {"now", "period"})

    def test_suspended(self):
        _, sits = veg.parse_situations(reply({"a": record(start=T0 - 60, end=T0 + 60, status="suspended"),
                                              "b": record(start=T0 - 60, end=T0 + 60, status="active")}))
        self.assertIsNone(veg.message_at(sits["a"], T0))
        self.assertIsNotNone(veg.message_at(sits["b"], T0))


class Merge(unittest.TestCase):
    def test_delta_and_full(self):
        _, old = veg.parse_situations(reply({"a": record(end=T0 + 60), "b": record(end=T0 + 60)}))
        _, delta = veg.parse_situations(reply({"b": record(end=T0 + 60, comment="Endret."),
                                               "c": record(end=T0 + 60)}, "INCREMENTAL"))
        merged = veg.merge_situations(old, delta, False, T0)
        self.assertEqual(set(merged), {"a", "b", "c"})
        self.assertEqual(merged["b"]["records"][0]["texts"], ["Endret."])
        self.assertEqual(set(veg.merge_situations(old, delta, True, T0)), {"b", "c"})

    def test_ended_dropped(self):
        _, old = veg.parse_situations(reply({"a": record(end=T0 - 1), "b": record()}))
        self.assertEqual(set(veg.merge_situations(old, {}, False, T0)), {"b"})  # no end: kept


class Answer(unittest.TestCase):
    def setUp(self):
        _, sits = veg.parse_situations(reply({"near": record(lat=59.92, lon=10.75),
                                              "far": record(lat=63.43, lon=10.39)}))
        veg.Data.cameras, veg.Data.sites, veg.Data.weather = {}, {}, {}
        veg.Data.situations, veg.Data.situations_at = sits, int(time.time())
        veg.Data.messages = (0, [])

    def test_radius(self):
        out = veg.answer(59.91, 10.75, 15, "")
        self.assertEqual(out["antall"], 1)
        self.assertEqual(out["meldinger"][0]["km"], 1.1)
        self.assertEqual(veg.answer(59.91, 10.75, 500, "")["antall"], 2)

    def test_no_empty_list_kept(self):
        """Asked before the first pull came in, then after."""
        sits = veg.Data.situations
        veg.Data.situations = {}
        self.assertEqual(veg.messages_now(), [])
        veg.Data.situations = sits
        self.assertEqual(len(veg.messages_now()), 2)


class Travel(unittest.TestCase):
    def test_utm(self):
        """Back from points made by the forward projection (Snyder's series)."""
        def forward(lat, lon):
            a, f, k0 = 6378137.0, 1 / 298.257223563, 0.9996
            e2 = f * (2 - f)
            ep2 = e2 / (1 - e2)
            p, d = math.radians(lat), math.radians(lon - 15)
            n = a / math.sqrt(1 - e2 * math.sin(p) ** 2)
            t, c = math.tan(p) ** 2, ep2 * math.cos(p) ** 2
            aa = d * math.cos(p)
            m = a * ((1 - e2 / 4 - 3 * e2 ** 2 / 64 - 5 * e2 ** 3 / 256) * p
                     - (3 * e2 / 8 + 3 * e2 ** 2 / 32 + 45 * e2 ** 3 / 1024) * math.sin(2 * p)
                     + (15 * e2 ** 2 / 256 + 45 * e2 ** 3 / 1024) * math.sin(4 * p)
                     - (35 * e2 ** 3 / 3072) * math.sin(6 * p))
            x = k0 * n * (aa + (1 - t + c) * aa ** 3 / 6 + (5 - 18 * t + t ** 2 + 72 * c - 58 * ep2) * aa ** 5 / 120)
            y = k0 * (m + n * math.tan(p) * (aa ** 2 / 2 + (5 - t + 9 * c + 4 * c ** 2) * aa ** 4 / 24
                                              + (61 - 58 * t + t ** 2 + 600 * c - 330 * ep2) * aa ** 6 / 720))
            return x + 500000, y
        self.assertEqual(veg.utm33_latlon(500000, 0), (0.0, 15.0))
        for lat, lon in ((59.91, 10.75), (60.39, 5.32), (63.43, 10.39), (58.97, 5.73), (69.65, 18.96)):
            back = veg.utm33_latlon(*forward(lat, lon))
            # Within a few metres, also in Bergen, 10° from the zone's meridian.
            self.assertAlmostEqual(back[0], lat, delta=1e-4)
            self.assertAlmostEqual(back[1], lon, delta=1e-4)

    def test_parse_and_near(self):
        routes = (f"<c {NS}><predefinedLocationReference id='1'><predefinedLocationName><values>"
                  "<value lang='no'>Grefsen - Bjerke</value></values></predefinedLocationName>"
                  "<posList>261318 6649580 262000 6650000</posList></predefinedLocationReference>"
                  "<predefinedLocationReference id='2'><predefinedLocationName><values>"
                  "<value lang='no'>Langt - Unna</value></values></predefinedLocationName>"
                  "<posList>-30621 6742669 -30603 6742707</posList></predefinedLocationReference></c>").encode()
        travel = (f"<c {NS}><physicalQuantity><predefinedLocationReference id='1'/><endOfPeriod>{iso(T0)}</endOfPeriod>"
                  "<travelTime><duration>540.0</duration></travelTime><freeFlowTravelTime><duration>300.0</duration>"
                  "</freeFlowTravelTime></physicalQuantity><physicalQuantity><predefinedLocationReference id='1'/>"
                  "<trafficStatusValue>congested</trafficStatusValue></physicalQuantity>"
                  f"<physicalQuantity><predefinedLocationReference id='2'/><endOfPeriod>{iso(T0)}</endOfPeriod>"
                  "<travelTime><duration>60.0</duration></travelTime></physicalQuantity></c>").encode()
        veg.Data.routes, veg.Data.travel = veg.parse_routes(routes), veg.parse_travel(travel)
        self.assertEqual(set(veg.Data.routes), {"1", "2"})
        self.assertEqual(veg.Data.travel["1"], {"s": 540.0, "fri": 300.0, "status": "congested", "t": T0})
        near = veg.travel_near(59.91, 10.73, 15, now=T0 + 60)
        self.assertEqual(len(near), 1)  # not the one in Bergen
        self.assertEqual({k: near[0][k] for k in ("navn", "min", "normal_min", "status")},
                         {"navn": "Grefsen - Bjerke", "min": 9, "normal_min": 5, "status": "congested"})
        self.assertLess(near[0]["km"], 1)
        self.assertEqual(veg.travel_near(59.91, 10.73, 15, now=T0 + veg.TRAVEL_OLD_S + 1), [])  # too old
        # The way back next to it, though a little farther than another route.
        veg.Data.routes = {"1": {"navn": "A - B", "punkter": [(59.910, 10.73)]},
                           "2": {"navn": "C - D", "punkter": [(59.911, 10.73)]},
                           "3": {"navn": "B - A", "punkter": [(59.912, 10.73)]}}
        veg.Data.travel = {k: {"s": 60.0, "t": T0} for k in "123"}
        self.assertEqual([r["navn"] for r in veg.travel_near(59.91, 10.73, 15, now=T0)], ["A - B", "B - A", "C - D"])
        # Whole pairs only, four at most: a lone route first, then a pair; the next pair left out.
        veg.Data.routes = {"1": {"navn": "L - M", "punkter": [(59.910, 10.73)]},
                           "2": {"navn": "A - B - C", "punkter": [(59.911, 10.73)]},
                           "3": {"navn": "C - B - A", "punkter": [(59.911, 10.73)]},
                           "4": {"navn": "X - Y", "punkter": [(59.912, 10.73)]},
                           "5": {"navn": "Y - X", "punkter": [(59.912, 10.73)]}}
        veg.Data.travel = {k: {"s": 60.0, "t": T0} for k in "12345"}
        self.assertEqual([r["navn"] for r in veg.travel_near(59.91, 10.73, 15, now=T0)],
                         ["L - M", "A - B - C", "C - B - A"])

    def test_chosen(self):
        veg.Data.routes = {"1": {"navn": "L - M", "punkter": [(59.910, 10.73)]},
                           "2": {"navn": "A - B", "punkter": [(59.95, 10.73)]},
                           "3": {"navn": "B - A", "punkter": [(59.95, 10.73)]},
                           "4": {"navn": "Langt - Unna", "punkter": [(60.39, 5.32)]},
                           "5": {"navn": "X - Y", "punkter": [(59.912, 10.73)]}}
        veg.Data.travel = {k: {"s": 120.0, "t": T0} for k in "1234"}  # none for 5
        # The list to choose from: near, timed ones only, a pair together, with ids.
        self.assertEqual([(r["id"], r["navn"]) for r in veg.routes_near(59.91, 10.73)],
                         [("1", "L - M"), ("2", "A - B"), ("3", "B - A")])
        # Chosen: as far away as they are, in the order given but a pair
        # together; unknown, stale or doubled ids left out; four at most.
        got = veg.travel_chosen(59.91, 10.73, ["3", "4", "1", "2", "9", "5", "3"], now=T0)
        self.assertEqual([r["navn"] for r in got], ["B - A", "A - B", "Langt - Unna", "L - M"])
        self.assertEqual(got[0]["min"], 2)
        self.assertGreater(got[2]["km"], 100)
        self.assertEqual(veg.travel_chosen(59.91, 10.73, ["1"], now=T0 + veg.TRAVEL_OLD_S + 1), [])
        # answer(): the chosen instead of the nearest.
        veg.Data.cameras = {}
        self.assertEqual([r["navn"] for r in veg.answer(59.91, 10.73, 15, "", ["4"])["reisetider"]], ["Langt - Unna"])
        # None of the chosen timed: the nearest instead of none.
        self.assertEqual([r["navn"] for r in veg.answer(59.91, 10.73, 15, "", ["9"])["reisetider"]][:1], ["L - M"])
        # The list cut between whole pairs: not "A - B" without "B - A".
        self.assertEqual([r["navn"] for r in veg.routes_near(59.91, 10.73, n=2)], ["L - M"])


def jpeg(w=1280, h=720):
    out = io.BytesIO()
    Image.new("RGB", (w, h), (90, 120, 150)).save(out, "JPEG")
    return out.getvalue()


class FakeResponse(io.BytesIO):
    headers = {}

    def __enter__(self):
        return self

    def __exit__(self, *a):
        return False


class Pictures(unittest.TestCase):
    def setUp(self):
        veg._images.clear()
        veg._made.clear()
        self.fetches = []

        def urlopen(req, timeout):
            self.fetches.append(req.full_url)
            return FakeResponse(jpeg())
        self.patch = mock.patch.object(veg.urllib.request, "urlopen", urlopen)
        self.patch.start()

    def tearDown(self):
        self.patch.stop()

    def test_made_and_kept(self):
        body, _ = veg.made_image("c1", 448, 336)
        self.assertEqual(Image.open(io.BytesIO(body)).size, (448, 336))
        veg.made_image("c1", 448, 336)
        self.assertEqual(len(self.fetches), 1)  # within IMAGE_S

    def test_refresh_drops_made_and_evicts_none(self):
        with mock.patch.object(veg, "IMAGE_CACHE", 2):
            veg.made_image("c1", 448, 336)
            veg.made_image("c2", 224, 168)
            veg._images["c1"] = (0, *veg._images["c1"][1:])  # due again
            veg.made_image("c1", 448, 336)
            self.assertEqual(set(veg._images), {"c1", "c2"})
            self.assertEqual(len(veg._made), 2)
            veg.made_image("c3", 448, 336)  # a new one: the oldest goes, with its made picture
            self.assertEqual(len(veg._images), 2)
            self.assertNotIn("c2", veg._images)
            self.assertFalse([k for k in veg._made if k[0] == "c2"])


class Http(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = veg.Server(("127.0.0.1", 0), veg.Handler)
        threading.Thread(target=cls.server.serve_forever, daemon=True).start()
        cls.base = f"http://127.0.0.1:{cls.server.server_address[1]}/veg/"
        veg.Data.cameras = {"c1": {"id": "c1", "navn": "Test", "retning": "", "veg": "", "lat": 59.9, "lon": 10.7}}

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()

    def get(self, path):
        try:
            with urllib.request.urlopen(self.base + path, timeout=5) as r:
                return r.status, r.read()
        except urllib.error.HTTPError as e:
            return e.code, e.read()

    def test_health(self):
        veg.Data.situations_at = int(time.time()) - 60
        code, body = self.get("helse")
        self.assertEqual(code, 200)
        self.assertTrue(json.loads(body)["ok"])
        veg.Data.situations_at = int(time.time()) - veg.HEALTH_STALE_S - 1
        self.assertEqual(self.get("helse")[0], 503)
        veg.Data.situations_at = 0
        self.assertEqual(self.get("helse")[0], 503)

    def test_sizes_refused(self):
        self.assertEqual(self.get("bilde?id=c1&w=300&h=200")[0], 400)
        self.assertEqual(self.get("bilde?id=nope&w=448&h=336")[0], 400)


if __name__ == "__main__":
    unittest.main()

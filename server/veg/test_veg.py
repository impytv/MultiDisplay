"""Tests for veg.py, on made-up DATEX replies. Run in the container, where
Pillow is:

    docker exec -w /app multidisplay-veg python -m unittest -v test_veg
"""

import io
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

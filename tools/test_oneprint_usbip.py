"""Discovery and client argument tests; no driver, network or extra packages."""
import ipaddress
import unittest
from types import SimpleNamespace
from unittest.mock import Mock, patch

import oneprint_usbip as mod


class DiscoveryTests(unittest.TestCase):
    def setUp(self):
        self.interfaces = {ipaddress.IPv4Interface("192.168.4.20/24")}

    def info(self, **kw):
        base = dict(name=f"Studio.{mod.SERVICE}", port=3240,
                    properties={b"v": b"1", b"busid": b"1-1"},
                    addresses=[ipaddress.IPv4Address("192.168.4.151").packed])
        base.update(kw)
        return SimpleNamespace(**base)

    def test_valid_and_sanitized(self):
        i = self.info(name=f"Office\x1b[31m.{mod.SERVICE}")
        self.assertEqual(mod.resolved_bridges(i, self.interfaces), [mod.Bridge("Office[31m", "192.168.4.151")])

    def test_invalid_records_rejected(self):
        for i in [self.info(port=9999), self.info(properties={b"v": b"2", b"busid": b"1-1"}),
                  self.info(addresses=[ipaddress.IPv4Address("10.0.0.2").packed]),
                  self.info(addresses=[ipaddress.IPv4Address("192.168.4.20").packed]),
                  self.info(addresses=[ipaddress.IPv4Address("192.168.4.255").packed]),
                  self.info(addresses=[b"short"]), self.info(name="host._ipp._tcp.local.")]:
            self.assertEqual(mod.resolved_bridges(i, self.interfaces), [])

    def test_browse_multiple_removed_and_stale(self):
        a, b, gone, stale, alias = (f"{n}.{mod.SERVICE}" for n in ("A", "B", "Gone", "Stale", "a-alias"))
        records = {
            a: self.info(name=a), alias: self.info(name=alias),
            b: self.info(name=b, addresses=[ipaddress.IPv4Address("192.168.4.152").packed]),
        }
        zc = SimpleNamespace(get_service_info=lambda kind, name, timeout: records.get(name))
        cancel = Mock()

        def browser(zc, kind, handlers):
            for name in (a, b, gone, stale, alias):
                handlers[0](zc, kind, name, SimpleNamespace(name="Added"))
            handlers[0](zc, kind, gone, SimpleNamespace(name="Removed"))
            return SimpleNamespace(cancel=cancel)

        with patch.object(mod.time, "sleep"):
            self.assertEqual(mod.discover(zc, browser, self.interfaces, duration=3),
                             [mod.Bridge("A", "192.168.4.151"), mod.Bridge("B", "192.168.4.152")])
        cancel.assert_called_once()

    def test_selection_and_explicit_confirmation(self):
        bridge = mod.choose([mod.Bridge("printer", "192.168.4.151")], ask=lambda _: "1", tell=Mock())
        run = Mock(return_value=SimpleNamespace(returncode=0))
        answers = iter(["y", "y"])
        self.assertEqual(mod.connect("C:/usbip.exe", bridge, ask=lambda _: next(answers), tell=Mock(), run=run), 0)
        self.assertEqual([c.args[0] for c in run.call_args_list],
                         [["C:/usbip.exe", "list", "-r", "192.168.4.151"],
                          ["C:/usbip.exe", "attach", "-r", "192.168.4.151", "-b", "1-1"]])
        self.assertEqual([c.kwargs["timeout"] for c in run.call_args_list], [15, 105])

    def test_decline_and_bad_choice(self):
        bridge = mod.Bridge("printer", "192.168.4.151")
        run = Mock(return_value=SimpleNamespace(returncode=0))
        mod.connect("usbip.exe", bridge, ask=lambda _: "no", tell=Mock(), run=run)
        run.assert_not_called()
        self.assertIsNone(mod.choose([bridge], ask=lambda _: "9", tell=Mock()))
        answers = iter(["y", "no"])
        mod.connect("usbip.exe", bridge, ask=lambda _: next(answers), tell=Mock(), run=run)
        run.assert_called_once_with(["usbip.exe", "list", "-r", "192.168.4.151"], timeout=15)


if __name__ == "__main__":
    unittest.main()

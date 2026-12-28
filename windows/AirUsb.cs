using System;
using System.Collections.Generic;
using System.Net;
using System.Net.Sockets;
using System.Text;

namespace OnePrintTray
{
    internal sealed class OnePrintTarget
    {
        public string Host;
        public int Port;
        public string BusId;
        public string Model;
    }

    /// <summary>
    /// Minimal multicast-DNS client for the firmware's AirUSB record
    /// (_usbip._tcp / _oneprint-usbip._tcp). No external dependency: the
    /// firmware advertises TXT model=OnePrint,v=1,busid=1-1.
    /// Two paths: multicast on 224.0.0.251:5353, then a unicast QU query
    /// straight to the configured device IP so a PC firewall that drops
    /// multicast responses can still resolve the device.
    /// </summary>
    internal static class AirUsbDiscovery
    {
        private static readonly IPAddress MdnsAddress = IPAddress.Parse("224.0.0.251");
        private static readonly string[] Services = new string[] { "_usbip._tcp.local", "_oneprint-usbip._tcp.local" };

        public static OnePrintTarget Discover(int timeoutMs)
        {
            return Discover(timeoutMs, null);
        }

        public static OnePrintTarget Discover(int timeoutMs, string unicastHost)
        {
            Dictionary<string, OnePrintTarget> targets = new Dictionary<string, OnePrintTarget>(StringComparer.OrdinalIgnoreCase);
            Dictionary<string, string> aRecords = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);

            try
            {
                using (UdpClient udp = new UdpClient())
                {
                    udp.Client.ReceiveTimeout = timeoutMs;
                    udp.Client.SetSocketOption(SocketOptionLevel.Socket, SocketOptionName.ReuseAddress, true);
                    udp.Client.Bind(new IPEndPoint(IPAddress.Any, 5353));
                    udp.JoinMulticastGroup(MdnsAddress);
                    byte[] query = BuildQuery(Services, false);
                    udp.Send(query, query.Length, new IPEndPoint(MdnsAddress, 5353));
                    ReceiveLoop(udp, timeoutMs, targets, aRecords);
                }
            }
            catch { }

            OnePrintTarget found = Pick(targets, aRecords);
            if (found != null) return found;

            if (!string.IsNullOrEmpty(unicastHost))
            {
                try { TryUnicast(unicastHost, timeoutMs, targets, aRecords); }
                catch { }
                found = Pick(targets, aRecords);
                if (found != null) return found;
            }
            return Pick(targets, aRecords);
        }

        private static void ReceiveLoop(UdpClient udp, int timeoutMs,
            Dictionary<string, OnePrintTarget> targets, Dictionary<string, string> aRecords)
        {
            DateTime deadline = DateTime.UtcNow.AddMilliseconds(timeoutMs);
            while (DateTime.UtcNow < deadline)
            {
                IPEndPoint from = new IPEndPoint(IPAddress.Any, 0);
                byte[] data;
                try { data = udp.Receive(ref from); }
                catch (SocketException) { break; }
                try { ParseRecords(data, from.Address.ToString(), targets, aRecords); }
                catch { }
                if (Pick(targets, aRecords) != null) return;
            }
        }

        private static void TryUnicast(string host, int timeoutMs,
            Dictionary<string, OnePrintTarget> targets, Dictionary<string, string> aRecords)
        {
            IPAddress address;
            if (!IPAddress.TryParse(host, out address)) return;
            using (UdpClient udp = new UdpClient())
            {
                udp.Client.ReceiveTimeout = timeoutMs;
                udp.Client.Bind(new IPEndPoint(IPAddress.Any, 0));
                udp.Client.SetSocketOption(SocketOptionLevel.Socket, SocketOptionName.ReuseAddress, true);
                byte[] query = BuildQuery(Services, true);
                udp.Send(query, query.Length, new IPEndPoint(address, 5353));
                DateTime deadline = DateTime.UtcNow.AddMilliseconds(timeoutMs);
                while (DateTime.UtcNow < deadline)
                {
                    IPEndPoint from = new IPEndPoint(IPAddress.Any, 0);
                    byte[] data;
                    try { data = udp.Receive(ref from); }
                    catch (SocketException) { break; }
                    try { ParseRecords(data, from.Address.ToString(), targets, aRecords); }
                    catch { }
                    if (Pick(targets, aRecords) != null) return;
                }
            }
        }

        private static OnePrintTarget Pick(Dictionary<string, OnePrintTarget> targets, Dictionary<string, string> aRecords)
        {
            OnePrintTarget best = null;
            foreach (OnePrintTarget t in targets.Values)
            {
                if (t == null || string.IsNullOrEmpty(t.Host)) continue;
                if (string.IsNullOrEmpty(t.BusId)) t.BusId = "1-1";
                if (best == null || (best.Model == null && t.Model != null)) best = t;
            }
            return best;
        }

        private static byte[] BuildQuery(string[] names, bool unicast)
        {
            List<byte> buf = new List<byte>();
            buf.AddRange(new byte[] { 0, 0, 0, 0, 0, (byte)names.Length, 0, 0, 0, 0, 0, 0 });
            foreach (string name in names)
            {
                foreach (string label in name.Split('.'))
                {
                    if (label.Length == 0) continue;
                    buf.Add((byte)label.Length);
                    buf.AddRange(Encoding.ASCII.GetBytes(label));
                }
                buf.Add(0);
                // PTR, IN; QU bit requests a unicast response.
                buf.AddRange(new byte[] { 0, 12, (byte)(unicast ? 0x80 : 0x00), 1 });
            }
            return buf.ToArray();
        }

        private static void ParseRecords(byte[] data, string fromAddress,
            Dictionary<string, OnePrintTarget> targets, Dictionary<string, string> aRecords)
        {
            if (data.Length < 12) return;
            int qd = (data[4] << 8) | data[5];
            int an = (data[6] << 8) | data[7];
            int ns = (data[8] << 8) | data[9];
            int ar = (data[10] << 8) | data[11];
            int total = an + ns + ar;
            int offset = 12;
            for (int i = 0; i < qd; i++)
            {
                string ignored;
                if (!ReadName(data, ref offset, out ignored)) return;
                if (offset + 4 > data.Length) return;
                offset += 4;
            }
            for (int i = 0; i < total; i++)
            {
                string name;
                if (!ReadName(data, ref offset, out name)) return;
                if (offset + 10 > data.Length) return;
                int type = (data[offset] << 8) | data[offset + 1];
                int rdlen = (data[offset + 8] << 8) | data[offset + 9];
                offset += 10;
                if (offset + rdlen > data.Length) return;

                if (type == 12) // PTR
                {
                    string instance;
                    int tmp = offset;
                    if (ReadName(data, ref tmp, out instance))
                    {
                        instance = TrimLocal(instance);
                        string trimmedName = TrimLocal(name);
                        if (instance.EndsWith("_usbip._tcp", StringComparison.OrdinalIgnoreCase) ||
                            trimmedName.EndsWith("_usbip._tcp", StringComparison.OrdinalIgnoreCase))
                        {
                            OnePrintTarget t;
                            if (!targets.TryGetValue(instance, out t))
                            {
                                t = new OnePrintTarget();
                                targets[instance] = t;
                            }
                        }
                    }
                }
                else if (type == 33) // SRV
                {
                    if (rdlen >= 6)
                    {
                        int port = (data[offset + 4] << 8) | data[offset + 5];
                        string target;
                        int tmp = offset + 6;
                        if (ReadName(data, ref tmp, out target))
                        {
                            string trimmedName = TrimLocal(name);
                            string key = LookupKey(name, targets);
                            OnePrintTarget t = null;
                            if (key != null)
                            {
                                targets.TryGetValue(key, out t);
                            }
                            else if (trimmedName.EndsWith("_usbip._tcp", StringComparison.OrdinalIgnoreCase))
                            {
                                t = new OnePrintTarget();
                                targets[trimmedName] = t;
                            }
                            if (t != null)
                            {
                                t.Port = port;
                                t.Host = TrimLocal(target);
                            }
                        }
                    }
                }
                else if (type == 16) // TXT
                {
                    string key = LookupKey(name, targets);
                    OnePrintTarget t;
                    if (key != null && targets.TryGetValue(key, out t))
                    {
                        int end = offset + rdlen;
                        int p = offset;
                        while (p < end)
                        {
                            int len = data[p++];
                            if (p + len > end) break;
                            string s = Encoding.UTF8.GetString(data, p, len);
                            p += len;
                            if (s.StartsWith("busid=", StringComparison.OrdinalIgnoreCase)) t.BusId = s.Substring(6).Trim();
                            if (s.StartsWith("model=", StringComparison.OrdinalIgnoreCase)) t.Model = s.Substring(6).Trim();
                        }
                    }
                }
                else if (type == 1 && rdlen == 4) // A
                {
                    aRecords[TrimLocal(name)] = string.Format("{0}.{1}.{2}.{3}", data[offset], data[offset + 1], data[offset + 2], data[offset + 3]);
                }
                offset += rdlen;
            }

            foreach (OnePrintTarget t in targets.Values)
            {
                if (string.IsNullOrEmpty(t.Host)) continue;
                string addr;
                if (aRecords.TryGetValue(t.Host, out addr)) t.Host = addr;
                else if (!IsAddress(t.Host)) t.Host = fromAddress;
            }
        }

        private static string LookupKey(string name, Dictionary<string, OnePrintTarget> targets)
        {
            string trimmed = TrimLocal(name);
            foreach (string key in targets.Keys)
            {
                if (string.Equals(key, trimmed, StringComparison.OrdinalIgnoreCase)) return key;
                if (trimmed.StartsWith(key + ".", StringComparison.OrdinalIgnoreCase)) return key;
                if (key.StartsWith(trimmed + ".", StringComparison.OrdinalIgnoreCase)) return key;
            }
            return null;
        }

        private static bool IsAddress(string s)
        {
            IPAddress parsed;
            return IPAddress.TryParse(s, out parsed);
        }

        private static string TrimLocal(string name)
        {
            if (name.EndsWith(".", StringComparison.Ordinal)) name = name.Substring(0, name.Length - 1);
            if (name.EndsWith(".local", StringComparison.OrdinalIgnoreCase)) name = name.Substring(0, name.Length - 6);
            return name;
        }

        private static bool ReadName(byte[] data, ref int offset, out string name)
        {
            name = null;
            StringBuilder sb = new StringBuilder();
            int p = offset;
            int nextOffset = -1;
            int guard = 0;
            bool terminated = false;
            while (p < data.Length)
            {
                if (guard++ > 128) return false;
                int len = data[p];
                if (len == 0)
                {
                    p++;
                    terminated = true;
                    break;
                }
                if ((len & 0xC0) == 0xC0)
                {
                    if (p + 1 >= data.Length) return false;
                    int ptr = ((len & 0x3F) << 8) | data[p + 1];
                    if (ptr >= data.Length) return false;
                    if (nextOffset < 0) nextOffset = p + 2;
                    p = ptr;
                    continue;
                }
                if ((len & 0xC0) != 0 || p + 1 + len > data.Length) return false;
                if (sb.Length > 0) sb.Append('.');
                sb.Append(Encoding.ASCII.GetString(data, p + 1, len));
                p += 1 + len;
            }
            if (!terminated) return false;
            offset = nextOffset >= 0 ? nextOffset : p;
            name = sb.ToString();
            return true;
        }
    }
}

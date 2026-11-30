// DMR Heard Log - Windows app for the heard log of the OpenGD77 TA8BMO build (MD-UV380).
// Reads the log over USB (CPS read command, area 0x50 / 0x51, see application/include/user_interface/heardLog.h),
// shows it in a table, saves CSV / TXT, clears it in the radio.
//
// Build (no install needed, the C# compiler comes with Windows): build.bat
// C# 5 / .NET Framework 4.x on purpose, so the exe runs on any Windows 10 / 11 as it is.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.IO.Ports;
using System.Linq;
using System.Text;
using System.Windows.Forms;
using Microsoft.Win32;

[assembly: System.Reflection.AssemblyTitle("DMR Heard Log")]
[assembly: System.Reflection.AssemblyVersion("1.1.0.0")]

namespace HeardLog
{
	public class Entry
	{
		public DateTime LastSeen, FirstSeen;
		public double FreqMHz;
		public string Kind, Type, Dst, Src, Ts, System;
		public int Cc, Count, Rssi;
	}

	// ------------------------------------------------------------------ protocol
	public interface ITransport
	{
		void Write(byte[] data);
		byte[] Read(int count);
	}

	public class SerialTransport : ITransport, IDisposable
	{
		readonly SerialPort port;
		readonly int timeoutMs;

		public SerialTransport(string name, int timeoutMs = 1500)
		{
			this.timeoutMs = timeoutMs;
			port = new SerialPort(name, 115200, Parity.None, 8, StopBits.One);
			port.DtrEnable = true;
			port.RtsEnable = true;
			port.ReadTimeout = timeoutMs;
			port.WriteTimeout = timeoutMs;
			port.Open();
			port.DiscardInBuffer();
		}

		public string Name { get { return port.PortName; } }

		public void Write(byte[] data)
		{
			port.Write(data, 0, data.Length);
		}

		public byte[] Read(int count)
		{
			byte[] buf = new byte[count];
			int got = 0;
			DateTime end = DateTime.Now.AddMilliseconds(timeoutMs + 500);
			while ((got < count) && (DateTime.Now < end))
			{
				try
				{
					got += port.Read(buf, got, count - got);
				}
				catch (TimeoutException)
				{
					break;
				}
			}
			if (got != count)
			{
				Array.Resize(ref buf, got);
			}
			return buf;
		}

		public void Dispose()
		{
			try
			{
				if (port.IsOpen)
				{
					port.Close();
				}
			}
			catch (Exception)
			{
			}
			port.Dispose();
		}
	}

	public static class Protocol
	{
		public const byte AreaLog = 0x50;
		public const byte AreaClear = 0x51;
		public const int EntrySize = 28;
		static readonly string[] Kinds = { "Voice", "Data", "DMR (scan)" };

		static byte[] Request(ITransport t, byte area, uint address)
		{
			byte[] q = { (byte)'R', area, (byte)(address >> 24), (byte)(address >> 16), (byte)(address >> 8), (byte)address, 0, 64 };
			t.Write(q);
			byte[] first = t.Read(1);
			if (first.Length == 0)
			{
				throw new IOException("No reply from the radio. Is it on, connected by USB and not in hotspot mode?");
			}
			if (first[0] == (byte)'-')
			{
				return null;
			}
			if (first[0] != (byte)'R')
			{
				throw new IOException("The radio replied unexpectedly (0x" + first[0].ToString("X2") + "). Does it have firmware with the heard log?");
			}
			byte[] len = t.Read(2);
			if (len.Length != 2)
			{
				throw new IOException("Incomplete reply from the radio.");
			}
			int n = (len[0] << 8) | len[1];
			byte[] data = t.Read(n);
			if (data.Length != n)
			{
				throw new IOException("Incomplete reply from the radio.");
			}
			return data;
		}

		public static List<Entry> ReadLog(ITransport t)
		{
			byte[] h = Request(t, AreaLog, 0xFFFFFFFF);
			if ((h == null) || (h.Length < 12))
			{
				throw new IOException("The radio has no heard log. Flash firmware with this feature.");
			}
			int count = BitConverter.ToUInt16(h, 2);
			uint nowSecs = BitConverter.ToUInt32(h, 4);
			DateTime readAt = DateTime.Now;
			List<Entry> list = new List<Entry>();
			for (int i = 0; i < count; i++)
			{
				byte[] d = Request(t, AreaLog, (uint)i);
				if ((d == null) || (d.Length < EntrySize))
				{
					break;
				}
				list.Add(Parse(d, nowSecs, readAt));
			}
			return list;
		}

		public static bool Clear(ITransport t)
		{
			return Request(t, AreaClear, 0) != null;
		}

		// Is an OpenGD77 radio on the other end? Asks for its radio info (CPS area 9), which every OpenGD77 build answers.
		public static bool IsRadio(ITransport t)
		{
			try
			{
				byte[] info = Request(t, 9, 0);
				return (info != null) && (info.Length >= 8);
			}
			catch (Exception)
			{
				return false;
			}
		}

		public static Entry Parse(byte[] d, uint nowSecs, DateTime readAt)
		{
			uint freq = BitConverter.ToUInt32(d, 0);
			uint dst = BitConverter.ToUInt32(d, 4);
			uint src = BitConverter.ToUInt32(d, 8);
			uint first = BitConverter.ToUInt32(d, 12);
			uint last = BitConverter.ToUInt32(d, 16);
			int kind = d[24];
			Entry e = new Entry();
			e.FreqMHz = freq / 100000.0;
			e.Kind = (kind < Kinds.Length) ? Kinds[kind] : kind.ToString();
			e.Type = (kind == 2) ? "" : (((dst >> 24) == 3) ? "PC" : "TG");
			e.Dst = (kind == 2) ? "" : (dst & 0xFFFFFF).ToString();
			e.Src = (src != 0) ? src.ToString() : "";
			e.Count = BitConverter.ToUInt16(d, 20);
			e.Cc = d[22];
			e.Ts = (d[23] < 2) ? ("TS" + (d[23] + 1)) : "-";
			e.Rssi = (sbyte)d[25];
			string[] sys = { "DMR", "Tier2", "Tier3", "Cap+", "ConP", "Hyt", "ENC" };
			e.System = (d[27] < sys.Length) ? sys[d[27]] : "DMR";
			e.LastSeen = readAt.AddSeconds(-Math.Max(0, (double)nowSecs - last));
			e.FirstSeen = readAt.AddSeconds(-Math.Max(0, (double)nowSecs - first));
			return e;
		}
	}

	public static class Export
	{
		public static readonly string[] Headers = { "Last seen", "Frequency MHz", "Kind", "TG/PC", "Dest", "From (ID)", "CC", "TS", "Count", "RSSI dBm", "First seen", "System" };

		public static string[] Row(Entry e)
		{
			return new string[] {
				e.LastSeen.ToString("yyyy-MM-dd HH:mm:ss"), e.FreqMHz.ToString("0.00000", CultureInfo.InvariantCulture), e.Kind, e.Type, e.Dst, e.Src,
				e.Cc.ToString(), e.Ts, e.Count.ToString(), e.Rssi.ToString(), e.FirstSeen.ToString("yyyy-MM-dd HH:mm:ss"), e.System ?? "" };
		}

		public static void Csv(string path, IEnumerable<Entry> rows)
		{
			StringBuilder sb = new StringBuilder();
			sb.AppendLine(string.Join(";", Headers));
			foreach (Entry e in rows)
			{
				sb.AppendLine(string.Join(";", Row(e)));
			}
			File.WriteAllText(path, sb.ToString(), new UTF8Encoding(true));
		}

		public static void Txt(string path, IList<Entry> rows)
		{
			int[] w = Headers.Select(h => h.Length).ToArray();
			List<string[]> cells = rows.Select(Row).ToList();
			foreach (string[] c in cells)
			{
				for (int i = 0; i < w.Length; i++)
				{
					w[i] = Math.Max(w[i], c[i].Length);
				}
			}
			StringBuilder sb = new StringBuilder();
			sb.AppendLine("DMR heard log, downloaded " + DateTime.Now.ToString("yyyy-MM-dd HH:mm:ss") + ", " + rows.Count + " entries");
			sb.AppendLine();
			sb.AppendLine(string.Join("  ", Headers.Select((h, i) => h.PadRight(w[i]))).TrimEnd());
			sb.AppendLine(string.Join("  ", w.Select(x => new string('-', x))));
			foreach (string[] c in cells)
			{
				sb.AppendLine(string.Join("  ", c.Select((s, i) => s.PadRight(w[i]))).TrimEnd());
			}
			File.WriteAllText(path, sb.ToString(), new UTF8Encoding(false));
		}
	}

	// ------------------------------------------------------------------ ports
	public static class Ports
	{
		// COM ports of USB serial devices (usbser driver: "\Device\USBSER000" in SERIALCOMM)
		public static HashSet<string> UsbSerial()
		{
			HashSet<string> usb = new HashSet<string>();
			try
			{
				using (RegistryKey k = Registry.LocalMachine.OpenSubKey(@"HARDWARE\DEVICEMAP\SERIALCOMM"))
				{
					if (k != null)
					{
						foreach (string name in k.GetValueNames())
						{
							if (name.IndexOf("USBSER", StringComparison.OrdinalIgnoreCase) >= 0)
							{
								object v = k.GetValue(name);
								if (v != null)
								{
									usb.Add(v.ToString());
								}
							}
						}
					}
				}
			}
			catch (Exception)
			{
			}
			return usb;
		}

		// The radio's port: one Windows knows as the OpenGD77 USB device, else a USB serial port that answers like an
		// OpenGD77 radio. Each other USB serial port is asked only once while it stays plugged in (notAnswering), so a
		// different device on it (an Arduino, ...) is not disturbed again and again.
		public static string FindRadio(HashSet<string> notAnswering)
		{
			List<KeyValuePair<string, string>> all = List();
			HashSet<string> present = new HashSet<string>(all.Select(p => p.Key));
			notAnswering.RemoveWhere(p => !present.Contains(p));

			foreach (KeyValuePair<string, string> p in all)
			{
				if (p.Value.EndsWith(RadioSuffix))
				{
					return p.Key;
				}
			}

			HashSet<string> usb = UsbSerial();
			foreach (KeyValuePair<string, string> p in all)
			{
				if (!usb.Contains(p.Key) || notAnswering.Contains(p.Key))
				{
					continue;
				}
				try
				{
					using (SerialTransport t = new SerialTransport(p.Key, 400))
					{
						if (Protocol.IsRadio(t))
						{
							return p.Key;
						}
					}
				}
				catch (Exception)
				{
				}
				notAnswering.Add(p.Key);
			}
			return null;
		}

		public const string RadioSuffix = "  - OpenGD77 radio";

		public static List<KeyValuePair<string, string>> List()
		{
			HashSet<string> radio = new HashSet<string>();
			try
			{
				using (RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Enum\USB\VID_1FC9&PID_0094"))
				{
					if (k != null)
					{
						foreach (string inst in k.GetSubKeyNames())
						{
							using (RegistryKey p = k.OpenSubKey(inst + @"\Device Parameters"))
							{
								object v = (p != null) ? p.GetValue("PortName") : null;
								if (v != null)
								{
									radio.Add(v.ToString());
								}
							}
						}
					}
				}
			}
			catch (Exception)
			{
			}
			return SerialPort.GetPortNames().Distinct()
				.OrderBy(p => radio.Contains(p) ? 0 : 1).ThenBy(p => p.Length).ThenBy(p => p)
				.Select(p => new KeyValuePair<string, string>(p, radio.Contains(p) ? (p + RadioSuffix) : p)).ToList();
		}
	}

	// ------------------------------------------------------------------ window
	public class MainForm : Form
	{
		ComboBox portBox;
		Button refreshPortsBtn, connectBtn, loadBtn, csvBtn, txtBtn, clearBtn;
		CheckBox autoBox;
		TextBox filterBox;
		DataGridView grid;
		Label statusLabel, connLabel, countLabel;
		Timer autoTimer;
		TabControl tabs;
		CryptoPanel crypto;
		DataPanel data;
		Timer watchTimer;// looks for the radio while not connected, notices it being unplugged
		CheckBox autoConnectBox;
		bool userDisconnected;// the user clicked Odpojit: no automatic connecting until the radio is plugged in again
		HashSet<string> notAnswering = new HashSet<string>();
		public bool NoAutoConnect;// self test
		SerialTransport conn;
		List<Entry> entries = new List<Entry>();
		List<KeyValuePair<string, string>> ports = new List<KeyValuePair<string, string>>();
		int sortColumn = 0;
		bool sortDesc = true;

		static readonly Color Accent = Color.FromArgb(0, 120, 215);

		public MainForm()
		{
			Text = "DMR Heard Log & Keys";
			Font = new Font("Segoe UI", 9.5f);
			ClientSize = new Size(1100, 620);
			MinimumSize = new Size(820, 420);
			StartPosition = FormStartPosition.CenterScreen;
			BackColor = Color.White;
			try
			{
				Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath);
			}
			catch (Exception)
			{
			}

			// --- top bar: connection
			Panel top = new Panel { Dock = DockStyle.Top, Height = 92, BackColor = Color.FromArgb(243, 246, 250), Padding = new Padding(12, 10, 12, 6) };
			Label title = new Label { Text = "DMR Heard Log", Font = new Font("Segoe UI Semibold", 14f), AutoSize = true, Location = new Point(12, 8), ForeColor = Color.FromArgb(30, 30, 30) };
			connLabel = new Label { Text = "● Disconnected", AutoSize = true, Location = new Point(190, 14), ForeColor = Color.Firebrick };
			autoConnectBox = new CheckBox { Text = "Connect automatically", AutoSize = true, Checked = true, Location = new Point(562, 13) };
			autoConnectBox.CheckedChanged += delegate { if (autoConnectBox.Checked) { userDisconnected = false; Watch(); } };

			Label portLbl = new Label { Text = "Port:", AutoSize = true, Location = new Point(14, 55) };
			portBox = new ComboBox { DropDownStyle = ComboBoxStyle.DropDownList, Location = new Point(52, 51), Width = 230 };
			refreshPortsBtn = MakeButton("↻", 288, 50, 34, false);
			refreshPortsBtn.Click += delegate { RefreshPorts(); };
			new ToolTip().SetToolTip(refreshPortsBtn, "Rescan COM ports");
			connectBtn = MakeButton("Connect", 330, 50, 100, true);
			connectBtn.Click += delegate { ToggleConnection(); };
			loadBtn = MakeButton("Read log", 440, 50, 110, false);
			loadBtn.Click += delegate { LoadLog(true); };
			autoBox = new CheckBox { Text = "Automatically every 5 s", AutoSize = true, Location = new Point(562, 55) };
			autoBox.CheckedChanged += delegate { autoTimer.Enabled = autoBox.Checked && (conn != null); };

			csvBtn = MakeButton("Save CSV", 0, 50, 100, false);
			txtBtn = MakeButton("Save TXT", 0, 50, 100, false);
			clearBtn = MakeButton("Clear in radio", 0, 50, 120, false);
			clearBtn.ForeColor = Color.Firebrick;
			csvBtn.Click += delegate { Save(true); };
			txtBtn.Click += delegate { Save(false); };
			clearBtn.Click += delegate { ClearRadio(); };
			csvBtn.Anchor = txtBtn.Anchor = clearBtn.Anchor = AnchorStyles.Top | AnchorStyles.Right;

			top.Controls.AddRange(new Control[] { title, connLabel, autoConnectBox, portLbl, portBox, refreshPortsBtn, connectBtn, loadBtn, autoBox, csvBtn, txtBtn, clearBtn });
			top.Resize += delegate { LayoutRight(top); };

			// --- filter bar
			Panel filterBar = new Panel { Dock = DockStyle.Top, Height = 38, Padding = new Padding(12, 6, 12, 4) };
			Label fl = new Label { Text = "Search:", AutoSize = true, Location = new Point(14, 11) };
			filterBox = new TextBox { Location = new Point(70, 8), Width = 260 };
			filterBox.TextChanged += delegate { Fill(); };
			countLabel = new Label { AutoSize = true, Location = new Point(345, 11), ForeColor = Color.DimGray };
			filterBar.Controls.AddRange(new Control[] { fl, filterBox, countLabel });

			// --- table
			grid = new DataGridView
			{
				Dock = DockStyle.Fill, ReadOnly = true, AllowUserToAddRows = false, AllowUserToDeleteRows = false, AllowUserToResizeRows = false,
				RowHeadersVisible = false, SelectionMode = DataGridViewSelectionMode.FullRowSelect, MultiSelect = true,
				AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill, BackgroundColor = Color.White, BorderStyle = BorderStyle.None,
				CellBorderStyle = DataGridViewCellBorderStyle.SingleHorizontal, GridColor = Color.FromArgb(230, 230, 230),
				EnableHeadersVisualStyles = false, ColumnHeadersHeight = 32, ColumnHeadersHeightSizeMode = DataGridViewColumnHeadersHeightSizeMode.DisableResizing
			};
			grid.ColumnHeadersDefaultCellStyle.BackColor = Color.FromArgb(243, 246, 250);
			grid.ColumnHeadersDefaultCellStyle.Font = new Font("Segoe UI Semibold", 9.5f);
			grid.ColumnHeadersDefaultCellStyle.SelectionBackColor = grid.ColumnHeadersDefaultCellStyle.BackColor;
			grid.DefaultCellStyle.SelectionBackColor = Color.FromArgb(204, 228, 247);
			grid.DefaultCellStyle.SelectionForeColor = Color.Black;
			grid.AlternatingRowsDefaultCellStyle.BackColor = Color.FromArgb(250, 251, 253);
			grid.RowTemplate.Height = 26;
			int[] weights = { 130, 95, 75, 50, 85, 85, 40, 45, 55, 60, 130, 55 };
			for (int i = 0; i < Export.Headers.Length; i++)
			{
				DataGridViewTextBoxColumn c = new DataGridViewTextBoxColumn { HeaderText = Export.Headers[i], FillWeight = weights[i], SortMode = DataGridViewColumnSortMode.Programmatic };
				grid.Columns.Add(c);
			}
			grid.Columns[1].DefaultCellStyle.Font = new Font("Consolas", 10f, FontStyle.Bold);
			grid.Columns[1].DefaultCellStyle.ForeColor = Accent;
			grid.ColumnHeaderMouseClick += delegate(object s, DataGridViewCellMouseEventArgs e)
			{
				if (e.ColumnIndex == sortColumn)
				{
					sortDesc = !sortDesc;
				}
				else
				{
					sortColumn = e.ColumnIndex;
					sortDesc = false;
				}
				Fill();
			};

			// --- status bar
			statusLabel = new Label { Dock = DockStyle.Bottom, Height = 28, Padding = new Padding(12, 6, 12, 0), BackColor = Color.FromArgb(243, 246, 250), ForeColor = Color.FromArgb(60, 60, 60),
				Text = "Connect the radio with a USB cable, turn it on, pick the port and click Connect." };

			// tabs: the heard log, the encryption keys
			tabs = new TabControl { Dock = DockStyle.Fill, Padding = new Point(14, 5) };
			TabPage logPage = new TabPage("Heard log") { BackColor = Color.White };
			logPage.Controls.Add(grid);
			logPage.Controls.Add(filterBar);
			TabPage dataPage = new TabPage("Data (LRRP / TMS)") { BackColor = Color.White };
			data = new DataPanel(() => conn, Status);
			dataPage.Controls.Add(data);
			TabPage keyPage = new TabPage("Encryption (keys & channels)") { BackColor = Color.White };
			crypto = new CryptoPanel(() => conn, Status);
			keyPage.Controls.Add(crypto);
			tabs.TabPages.Add(logPage);
			tabs.TabPages.Add(dataPage);
			tabs.TabPages.Add(keyPage);

			Controls.Add(tabs);
			Controls.Add(top);
			Controls.Add(statusLabel);

			autoTimer = new Timer { Interval = 5000 };
			autoTimer.Tick += delegate { LoadLog(false); };
			FormClosing += delegate { Disconnect(); };
			watchTimer = new Timer { Interval = 2000 };
			watchTimer.Tick += delegate { Watch(); };
			Shown += delegate
			{
				if (!NoAutoConnect)
				{
					watchTimer.Start();
					Watch();
				}
			};

			LayoutRight(top);
			RefreshPorts();
			UpdateButtons();
			Fill();
		}

		Button MakeButton(string text, int x, int y, int w, bool primary)
		{
			Button b = new Button { Text = text, Location = new Point(x, y), Size = new Size(w, 30), FlatStyle = FlatStyle.Flat, Cursor = Cursors.Hand };
			b.FlatAppearance.BorderColor = primary ? Accent : Color.FromArgb(200, 200, 200);
			b.BackColor = primary ? Accent : Color.White;
			b.ForeColor = primary ? Color.White : Color.FromArgb(30, 30, 30);
			return b;
		}

		void LayoutRight(Control top)
		{
			int x = top.ClientSize.Width - 12;
			foreach (Button b in new Button[] { clearBtn, txtBtn, csvBtn })
			{
				x -= b.Width;
				b.Location = new Point(x, 50);
				x -= 8;
			}
		}

		void Status(string s)
		{
			statusLabel.Text = s;
		}

		void RefreshPorts()
		{
			string previous = (portBox.SelectedIndex >= 0) ? ports[portBox.SelectedIndex].Key : null;
			ports = Ports.List();
			portBox.Items.Clear();
			foreach (KeyValuePair<string, string> p in ports)
			{
				portBox.Items.Add(p.Value);
			}
			int idx = ports.FindIndex(p => p.Key == previous);
			if (ports.Count > 0)
			{
				portBox.SelectedIndex = (idx >= 0) ? idx : 0;
			}
			else
			{
				Status("No COM port. Connect the radio and turn it on, then click ↻.");
			}
		}

		void UpdateButtons()
		{
			bool on = (conn != null);
			connectBtn.Text = on ? "Disconnect" : "Connect";
			connLabel.Text = on ? ("● Connected (" + conn.Name + ")") : "● Disconnected";
			connLabel.ForeColor = on ? Color.SeaGreen : Color.Firebrick;
			portBox.Enabled = refreshPortsBtn.Enabled = !on;
			loadBtn.Enabled = clearBtn.Enabled = on;
			autoTimer.Enabled = on && autoBox.Checked;
			csvBtn.Enabled = txtBtn.Enabled = (entries.Count > 0);
			if (crypto != null)
			{
				crypto.SetEnabled();
			}
			if (data != null)
			{
				data.SetEnabled();
			}
		}

		void ToggleConnection()
		{
			if (conn != null)
			{
				userDisconnected = true;
				Disconnect();
				Status("Disconnected. (Auto-connect resumes after the radio is re-plugged.)");
				return;
			}
			if (portBox.SelectedIndex < 0)
			{
				MessageBox.Show(this, "Pick the radio COM port.", "Port", MessageBoxButtons.OK, MessageBoxIcon.Information);
				return;
			}
			userDisconnected = false;
			ConnectTo(ports[portBox.SelectedIndex].Key, false);
		}

		bool ConnectTo(string port, bool automatic)
		{
			try
			{
				conn = new SerialTransport(port);
			}
			catch (Exception ex)
			{
				conn = null;
				if (automatic)
				{
					Status("The radio is on " + port + ", but the port is busy (CPS?). Retrying...");
				}
				else
				{
					MessageBox.Show(this, "Port " + port + " cannot be opened.\n\n" + ex.Message + "\n\nIs another program (CPS) holding it open?", "Connection", MessageBoxButtons.OK, MessageBoxIcon.Warning);
				}
				return false;
			}
			UpdateButtons();
			Status((automatic ? "Radio found on " : "Connected to ") + port + ". Reading log...");
			LoadLog(!automatic);
			return conn != null;
		}

		// Every 2 s: the radio unplugged? the radio plugged in?
		void Watch()
		{
			if (NoAutoConnect)
			{
				return;
			}

			string[] present = SerialPort.GetPortNames();

			if (conn != null)
			{
				if (!present.Contains(conn.Name))
				{
					Disconnect();
					RefreshPorts();
					Status("Radio unplugged. Waiting for it to be plugged in again...");
				}
				return;
			}

			if (userDisconnected)
			{
				// plugged out and in again: automatic again
				if ((portBox.SelectedIndex < 0) || !present.Contains(ports[portBox.SelectedIndex].Key))
				{
					userDisconnected = false;
				}
				return;
			}

			if (!autoConnectBox.Checked)
			{
				return;
			}

			string radio = Ports.FindRadio(notAnswering);
			if (radio == null)
			{
				if (entries.Count == 0)
				{
					Status("Looking for the radio... connect it with a USB cable and turn it on.");
				}
				return;
			}

			RefreshPorts();
			int i = ports.FindIndex(p => p.Key == radio);
			if (i >= 0)
			{
				portBox.SelectedIndex = i;
			}
			ConnectTo(radio, true);
		}

		void Disconnect()
		{
			if (conn != null)
			{
				conn.Dispose();
				conn = null;
			}
			UpdateButtons();
		}

		void LoadLog(bool showErrors)
		{
			if (conn == null)
			{
				return;
			}
			Cursor = Cursors.WaitCursor;
			try
			{
				entries = Protocol.ReadLog(conn);
				Fill();
				Status("Read " + entries.Count + " entries at " + DateTime.Now.ToString("HH:mm:ss") + ".");
			}
			catch (Exception ex)
			{
				if (showErrors)
				{
					MessageBox.Show(this, ex.Message, "Reading from radio", MessageBoxButtons.OK, MessageBoxIcon.Warning);
				}
				Status("Read failed: " + ex.Message);
				if (ex is IOException || ex is InvalidOperationException || ex is UnauthorizedAccessException)
				{
					Disconnect();
				}
			}
			finally
			{
				Cursor = Cursors.Default;
				UpdateButtons();
			}
		}

		IEnumerable<Entry> VisibleEntries()
		{
			string f = filterBox.Text.Trim().ToLowerInvariant();
			IEnumerable<Entry> q = entries;
			if (f.Length > 0)
			{
				q = q.Where(e => Export.Row(e).Any(c => c.ToLowerInvariant().Contains(f)));
			}
			Func<Entry, IComparable> key;
			switch (sortColumn)
			{
				case 1: key = e => e.FreqMHz; break;
				case 2: key = e => e.Kind; break;
				case 3: key = e => e.Type; break;
				case 4: key = e => (e.Dst.Length == 0) ? -1L : long.Parse(e.Dst); break;
				case 5: key = e => (e.Src.Length == 0) ? -1L : long.Parse(e.Src); break;
				case 6: key = e => e.Cc; break;
				case 7: key = e => e.Ts; break;
				case 8: key = e => e.Count; break;
				case 9: key = e => e.Rssi; break;
				case 10: key = e => e.FirstSeen; break;
				case 11: key = e => e.System; break;
				default: key = e => e.LastSeen; break;
			}
			return sortDesc ? q.OrderByDescending(key) : q.OrderBy(key);
		}

		void Fill()
		{
			List<Entry> rows = VisibleEntries().ToList();
			grid.SuspendLayout();
			grid.Rows.Clear();
			foreach (Entry e in rows)
			{
				int i = grid.Rows.Add(Export.Row(e));
				if (e.Kind == "Data")
				{
					grid.Rows[i].Cells[2].Style.ForeColor = Color.DarkOrange;
				}
				else if (e.Kind.StartsWith("DMR"))
				{
					grid.Rows[i].Cells[2].Style.ForeColor = Color.DimGray;
				}
			}
			for (int c = 0; c < grid.Columns.Count; c++)
			{
				grid.Columns[c].HeaderCell.SortGlyphDirection = (c == sortColumn) ? (sortDesc ? SortOrder.Descending : SortOrder.Ascending) : SortOrder.None;
			}
			grid.ResumeLayout();
			int freqs = entries.Select(e => e.FreqMHz).Distinct().Count();
			countLabel.Text = (entries.Count == 0) ? "No entries" :
				(rows.Count + " of " + entries.Count + " entries, " + freqs + " frequencies");
			UpdateButtons();
		}

		void Save(bool csv)
		{
			List<Entry> rows = VisibleEntries().ToList();
			if (rows.Count == 0)
			{
				return;
			}
			using (SaveFileDialog d = new SaveFileDialog())
			{
				d.FileName = "dmr_heard_" + DateTime.Now.ToString("yyyyMMdd_HHmmss") + (csv ? ".csv" : ".txt");
				d.Filter = csv ? "CSV (*.csv)|*.csv" : "Text (*.txt)|*.txt";
				if (d.ShowDialog(this) != DialogResult.OK)
				{
					return;
				}
				try
				{
					if (csv)
					{
						Export.Csv(d.FileName, rows);
					}
					else
					{
						Export.Txt(d.FileName, rows);
					}
					Status("Saved " + rows.Count + " entries: " + d.FileName);
				}
				catch (Exception ex)
				{
					MessageBox.Show(this, ex.Message, "Save", MessageBoxButtons.OK, MessageBoxIcon.Warning);
				}
			}
		}

		void ClearRadio()
		{
			if (conn == null)
			{
				return;
			}
			if (MessageBox.Show(this, "Really clear the whole heard log in the radio?\nThis cannot be undone (what is here in the table stays).", "Clear in radio",
					MessageBoxButtons.YesNo, MessageBoxIcon.Warning, MessageBoxDefaultButton.Button2) != DialogResult.Yes)
			{
				return;
			}
			try
			{
				if (Protocol.Clear(conn))
				{
					Status("Log cleared in the radio.");
				}
			}
			catch (Exception ex)
			{
				MessageBox.Show(this, ex.Message, "Clear in radio", MessageBoxButtons.OK, MessageBoxIcon.Warning);
			}
		}

		// --- for the self test only
		public void ShowCryptoDemo()
		{
			tabs.SelectedIndex = 2;
			crypto.ShowDemo(Program.demoCfg, Program.demoChannels);
			Application.DoEvents();
		}

		public void ShowDataDemo()
		{
			tabs.SelectedIndex = 1;
			data.ShowDemo(Program.demoData);
			Application.DoEvents();
		}

		public void ShowEntries(List<Entry> list)
		{
			entries = list;
			Fill();
		}
	}

	// ------------------------------------------------------------------ self test (HeardLog.exe --selftest out.png)
	class FakeRadio : ITransport
	{
		public List<byte[]> Entries = new List<byte[]>();
		public List<byte[]> DataMsgs = new List<byte[]>();

		public static byte[] MakeData(uint src, uint dst, int lat5, int lon5, ushort port, byte kind, byte flags, string tmsText)
		{
			byte[] d = new byte[104];
			BitConverter.GetBytes(src).CopyTo(d, 0);
			BitConverter.GetBytes(dst).CopyTo(d, 4);
			BitConverter.GetBytes((uint)3590).CopyTo(d, 8);
			BitConverter.GetBytes(lat5).CopyTo(d, 12);
			BitConverter.GetBytes(lon5).CopyTo(d, 16);
			BitConverter.GetBytes(port).CopyTo(d, 28);
			d[32] = kind; d[33] = flags; d[34] = 0; d[36] = 3;
			int len = 2;
			if (tmsText != null)
			{
				d[37] = 0; d[38] = 2; // a tiny TMS header so the text starts after it
				int o = 39;
				foreach (char c in tmsText) { d[o++] = (byte)c; d[o++] = 0; }
				len = o - 37;
			}
			BitConverter.GetBytes((ushort)len).CopyTo(d, 30);
			return d;
		}
		public uint Now = 3600;
		List<byte> pending = new List<byte>();

		public byte[] Table = MakeTable();
		public byte[] Saved;

		static byte[] MakeTable()
		{
			byte[] t = new byte[CryptoConfig.Size];
			BitConverter.GetBytes(0x4B524D44U).CopyTo(t, 0);
			t[4] = 1;
			BitConverter.GetBytes((ushort)1024).CopyTo(t, 6);
			t[8] = 20;
			for (int i = 0; i < 5; i++)
			{
				t[12 + (i * 20) + 5] = (byte)(i + 1);
			}
			return t;
		}

		public void Write(byte[] q)
		{
			byte area = q[1];
			uint addr = ((uint)q[2] << 24) | ((uint)q[3] << 16) | ((uint)q[4] << 8) | q[5];
			int len = (q[6] << 8) | q[7];
			byte[] data;
			if (q[0] == (byte)'X')
			{
				if (area == 0x52)
				{
					Array.Copy(q, 8, Table, (int)addr, len);
				}
				else if (area == 0x53)
				{
					Saved = (byte[])Table.Clone();
				}
				pending.Add((byte)'X');
				pending.Add(area);
				return;
			}
			if (area == 0x52)
			{
				data = new byte[Math.Min(len, Table.Length - (int)addr)];
				Array.Copy(Table, (int)addr, data, 0, data.Length);
			}
			else if (area == 0x54)
			{
				data = new byte[28];
				if ((addr == 1) || (addr == 2) || (addr == 7))
				{
					data[0] = 1;
					data[1] = (byte)((addr == 2) ? 1 : 2);
					BitConverter.GetBytes((uint)(43800000 + (addr * 1250))).CopyTo(data, 4);
					Encoding.ASCII.GetBytes("Channel " + addr).CopyTo(data, 12);
				}
			}
			else if (area == 0x55)
			{
				if (addr == 0xFFFFFFFF)
				{
					data = new byte[16];
					BitConverter.GetBytes((ushort)1).CopyTo(data, 0);
					BitConverter.GetBytes((ushort)DataMsgs.Count).CopyTo(data, 2);
					BitConverter.GetBytes(Now).CopyTo(data, 4);
					BitConverter.GetBytes((ushort)104).CopyTo(data, 8);
				}
				else if (addr < DataMsgs.Count)
				{
					data = DataMsgs[(int)addr];
				}
				else
				{
					pending.Add((byte)'-'); return;
				}
			}
			else if (area == Protocol.AreaClear)
			{
				Entries.Clear();
				data = new byte[0];
			}
			else if (addr == 0xFFFFFFFF)
			{
				data = new byte[12];
				BitConverter.GetBytes((ushort)1).CopyTo(data, 0);
				BitConverter.GetBytes((ushort)Entries.Count).CopyTo(data, 2);
				BitConverter.GetBytes(Now).CopyTo(data, 4);
				BitConverter.GetBytes((ushort)28).CopyTo(data, 8);
			}
			else if (addr < Entries.Count)
			{
				data = Entries[(int)addr];
			}
			else
			{
				pending.Add((byte)'-');
				return;
			}
			pending.Add((byte)'R');
			pending.Add((byte)(data.Length >> 8));
			pending.Add((byte)data.Length);
			pending.AddRange(data);
		}

		public byte[] Read(int n)
		{
			byte[] r = pending.Take(n).ToArray();
			pending.RemoveRange(0, r.Length);
			return r;
		}

		public static byte[] Make(uint freq, uint dst, uint src, uint first, uint last, ushort count, byte cc, byte ts, byte kind, sbyte rssi)
		{
			byte[] d = new byte[28];
			BitConverter.GetBytes(freq).CopyTo(d, 0);
			BitConverter.GetBytes(dst).CopyTo(d, 4);
			BitConverter.GetBytes(src).CopyTo(d, 8);
			BitConverter.GetBytes(first).CopyTo(d, 12);
			BitConverter.GetBytes(last).CopyTo(d, 16);
			BitConverter.GetBytes(count).CopyTo(d, 20);
			d[22] = cc;
			d[23] = ts;
			d[24] = kind;
			d[25] = (byte)rssi;
			d[26] = 1;
			return d;
		}
	}

	static class Program
	{
		public static CryptoConfig demoCfg;
		public static List<ChannelInfo> demoChannels;
		public static List<DataMsg> demoData;

		[STAThread]
		static int Main(string[] args)
		{
			Application.EnableVisualStyles();
			Application.SetCompatibleTextRenderingDefault(false);

			if ((args.Length > 0) && (args[0] == "--selftest"))
			{
				return SelfTest((args.Length > 1) ? args[1] : null);
			}

			Application.Run(new MainForm());
			return 0;
		}

		static int SelfTest(string png)
		{
			FakeRadio f = new FakeRadio();
			f.Entries.Add(FakeRadio.Make(43937500, (3u << 24) | 2305566, 2309999, 3000, 3590, 2, 3, 0, 1, -101));
			f.Entries.Add(FakeRadio.Make(14650000, 0, 0, 3595, 3595, 1, 7, 2, 2, -112));
			f.Entries.Add(FakeRadio.Make(43815000, 2302, 2301234, 100, 3500, 7, 1, 1, 0, -87));
			f.Entries.Add(FakeRadio.Make(43860000, 9, 2307777, 1200, 3300, 15, 1, 0, 0, -95));
			List<Entry> list = Protocol.ReadLog(f);
			bool ok = (list.Count == 4) && (list[0].Type == "PC") && (list[0].Dst == "2305566") && (Math.Abs(list[0].FreqMHz - 439.375) < 1e-9) &&
				(list[1].Kind == "DMR (scan)") && (list[1].Ts == "-") && (list[2].Ts == "TS2") && (list[2].Count == 7) && (list[2].Rssi == -87);
			string dir = Path.GetTempPath();
			Export.Csv(Path.Combine(dir, "heardlog_selftest.csv"), list);
			Export.Txt(Path.Combine(dir, "heardlog_selftest.txt"), list);
			ok = ok && File.ReadAllText(Path.Combine(dir, "heardlog_selftest.csv")).Contains("439.37500;Data;PC;2305566;2309999;3;TS1;2;-101");
			ok = ok && Protocol.Clear(f) && (Protocol.ReadLog(f).Count == 0);

			// key table: read, change, write, read back
			CryptoConfig cc = CryptoProtocol.ReadConfig(f);
			cc.SetUsed(0, true);
			cc.SetKey(0, new byte[] { 0x12, 0x34, 0x56, 0x78, 0x9A });
			cc.SetKid(0, 7);
			cc.SetName(0, "Club");
			cc.SetChanKey(7, 1);
			cc.SetVfoKey(1, 1);
			CryptoProtocol.WriteConfig(f, cc);
			CryptoConfig back = CryptoProtocol.ReadConfig(f);
			List<ChannelInfo> chs = CryptoProtocol.ReadChannels(f, null);
			ok = ok && (f.Saved != null) && back.Used(0) && (back.Key(0)[4] == 0x9A) && (back.Kid(0) == 7) && (back.Name(0) == "Club") &&
				(back.ChanKey(7) == 1) && (back.VfoKey(1) == 1) && (back.ChanKey(1) == 0) && (chs.Count == 3) && chs[1].Name == "Channel 2" && !chs[1].Digital;
			demoCfg = back;
			demoChannels = chs;

			// data log (LRRP position + TMS text)
			f.DataMsgs.Add(FakeRadio.MakeData(2302540, 601, 4985485, 1512345, 4001, 2, 0x09, null));       // LRRP group pos
			f.DataMsgs.Add(FakeRadio.MakeData(2302541, 2302540, 0, 0, 4007, 2, 0x00, "Hello from patrol"));    // TMS text
			f.DataMsgs.Add(FakeRadio.MakeData(2302542, 601, -3350000, -7025000, 4001, 2, 0x09, null));     // LRRP south/west
			List<DataMsg> dmsgs = DataProtocol.ReadLog(f);
			ok = ok && (dmsgs.Count == 3) && dmsgs[0].HasPos && Math.Abs(dmsgs[0].Lat - 49.85485) < 1e-5 &&
				dmsgs[0].TypeName() == "LRRP" && dmsgs[1].TypeName() == "TMS" && dmsgs[1].Text() == "Hello from patrol" &&
				dmsgs[2].Lat < 0 && dmsgs[2].Lon < 0 && dmsgs[0].Group;
			demoData = dmsgs;

			if (png != null)
			{
				MainForm form = new MainForm();
				form.NoAutoConnect = true;
				form.ShowEntries(list);
				form.Show();
				if (png.Contains("keys"))
				{
					form.ShowCryptoDemo();
				}
				if (png.Contains("data"))
				{
					form.ShowDataDemo();
				}
				Application.DoEvents();
				using (Bitmap bmp = new Bitmap(form.Width, form.Height))
				{
					form.DrawToBitmap(bmp, new Rectangle(0, 0, form.Width, form.Height));
					bmp.Save(png, System.Drawing.Imaging.ImageFormat.Png);
				}
				form.Close();
			}
			Console.WriteLine(ok ? "SELFTEST OK" : "SELFTEST FAILED");
			return ok ? 0 : 1;
		}
	}
}

// "Data (LRRP / TMS)" tab of the DMR Heard Log app: the DMR data messages the radio received, with the position
// found in LRRP messages shown as coordinates, on a small built-in map, and openable in the browser (OpenStreetMap).
// The log is read over USB, area 0x55 (dmrData.h: dmrDataCpsRead): address 0xFFFFFFFF = header, n = n-th newest.
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Globalization;
using System.IO;
using System.Text;
using System.Windows.Forms;

namespace HeardLog
{
	public class DataMsg
	{
		public uint Src, Dst, IpSrc, IpDst;
		public DateTime When;
		public int Lat5, Lon5;
		public ushort Port, Len;
		public byte Kind, Flags, Slot, Sap, Cc;
		public byte Dpf = 0xFF;// data packet format; 0xFF = this firmware (CPS header version < 2) does not report it
		public byte[] Head = new byte[64];

		public bool HasPos { get { return (Flags & 0x01) != 0; } }
		public bool Group { get { return (Flags & 0x08) != 0; } }
		public double Lat { get { return Lat5 / 100000.0; } }
		public double Lon { get { return Lon5 / 100000.0; } }

		public string TypeName()
		{
			switch (Kind)
			{
				case 0: return "SD";
				case 1: return "SD-GPS";
				case 3: return "ICMP";
				case 4: return "IP";
				case 5: return "DATA";
				case 6: return "RESP";
			}
			switch (Port)
			{
				case 4001: return "LRRP";
				case 4005: case 4024: return "ARS";
				case 4007: return "TMS";
				case 4008: return "TELE";
				case 5016: return "ETSI";
				default: return "UDP";
			}
		}

		// Service Access Point (ETSI TS 102 361-1): tells IP data from header-compressed IP, proprietary, short data, ...
		public string SapName()
		{
			switch (Sap)
			{
				case 0: return "0 UDT";
				case 2: return "2 TCP/IP hdr-comp";
				case 3: return "3 UDP/IP hdr-comp";
				case 4: return "4 IP";
				case 5: return "5 ARP";
				case 9: return "9 Proprietary";
				case 10: return "10 Short Data";
				default: return Sap.ToString();
			}
		}

		// Data Packet Format (low nibble of the data header). "-" when the firmware is too old to report it.
		public string DpfName()
		{
			switch (Dpf)
			{
				case 0: return "0 UDT";
				case 1: return "1 Response";
				case 2: return "2 Unconfirmed";
				case 3: return "3 Confirmed";
				case 13: return "13 SD Defined";
				case 14: return "14 SD Raw";
				case 15: return "15 Proprietary";
				case 0xFF: return "-";
				default: return Dpf.ToString();
			}
		}

		// TMS / ETSI text: UTF-16LE, as the radio shows it (menuLRRP lrrpTextPreview)
		public string Text()
		{
			if ((Port != 4007) && (Port != 5016))
			{
				return "";
			}
			int n = Math.Min((int)Len, 64);
			int o = (Port == 4007) ? 2 : 0;
			for (; (o + 1) < n; o++)
			{
				if ((Head[o] >= 32) && (Head[o] < 127) && (Head[o + 1] == 0) && (((o + 3) >= n) || (Head[o + 3] == 0)))
				{
					break;
				}
			}
			StringBuilder sb = new StringBuilder();
			for (; (o + 1) < n; o += 2)
			{
				byte c = Head[o];
				sb.Append(((Head[o + 1] == 0) && (c >= 32) && (c < 127)) ? (char)c : '?');
			}
			return sb.ToString();
		}

		// Classic hex + ASCII dump of the message bytes (the UDP payload for UDP, the message from its start otherwise)
		public string HexDump()
		{
			int n = Math.Min((int)Len, 64);
			if (n <= 0)
			{
				n = 64;// nothing said how long: show what we kept
			}
			StringBuilder sb = new StringBuilder();
			sb.Append("Type: ").Append(TypeName());
			if (Port != 0)
			{
				sb.Append("   UDP port ").Append(Port);
			}
			sb.Append("   ").Append(Len).Append(" B").Append("\r\n");
			sb.Append("SAP ").Append(SapName()).Append("   DPF ").Append(DpfName()).Append("   CC ").Append(Cc).Append("\r\n");
			if ((IpSrc | IpDst) != 0)
			{
				sb.Append("src ").Append(Ip(IpSrc)).Append("  dst ").Append(Ip(IpDst)).Append("\r\n");
			}
			string txt = Text();
			if (txt.Length > 0)
			{
				sb.Append("Text: ").Append(txt).Append("\r\n");
			}
			sb.Append("\r\n");
			for (int i = 0; i < n; i += 16)
			{
				sb.Append(i.ToString("X4")).Append("  ");
				StringBuilder asc = new StringBuilder();
				for (int k = 0; k < 16; k++)
				{
					if ((i + k) < n)
					{
						byte c = Head[i + k];
						sb.Append(c.ToString("X2")).Append(' ');
						asc.Append((c >= 32 && c < 127) ? (char)c : '.');
					}
					else
					{
						sb.Append("   ");
					}
					if (k == 7) { sb.Append(' '); }
				}
				sb.Append(' ').Append(asc).Append("\r\n");
			}
			return sb.ToString();
		}

		public string Info()
		{
			string t = Text();
			if (t.Length > 0)
			{
				return t;
			}
			if (HasPos)
			{
				return Lat.ToString("0.00000", CultureInfo.InvariantCulture) + " " + Lon.ToString("0.00000", CultureInfo.InvariantCulture);
			}
			if ((IpSrc | IpDst) != 0)
			{
				return Ip(IpDst) + ":" + Port;
			}
			return Len + " B";
		}

		static string Ip(uint v)
		{
			return ((v >> 24) & 0xFF) + "." + ((v >> 16) & 0xFF) + "." + ((v >> 8) & 0xFF) + "." + (v & 0xFF);
		}
	}

	public static class DataProtocol
	{
		const byte Area = 0x55;

		static byte[] Read(ITransport t, uint address, int length)
		{
			byte[] q = { (byte)'R', Area, (byte)(address >> 24), (byte)(address >> 16), (byte)(address >> 8), (byte)address, (byte)(length >> 8), (byte)length };
			t.Write(q);
			byte[] first = t.Read(1);
			if (first.Length == 0)
			{
				throw new IOException("No reply from the radio.");
			}
			if (first[0] == (byte)'-')
			{
				return null;
			}
			if (first[0] != (byte)'R')
			{
				throw new IOException("Unexpected reply from the radio (0x" + first[0].ToString("X2") + ").");
			}
			byte[] len = t.Read(2);
			int n = (len.Length == 2) ? ((len[0] << 8) | len[1]) : -1;
			byte[] data = (n >= 0) ? t.Read(n) : new byte[0];
			if ((n < 0) || (data.Length != n))
			{
				throw new IOException("Incomplete reply from the radio.");
			}
			return data;
		}

		public static List<DataMsg> ReadLog(ITransport t)
		{
			byte[] h = Read(t, 0xFFFFFFFF, 16);
			if ((h == null) || (h.Length < 12))
			{
				throw new IOException("The radio has no data log. Flash firmware with this feature.");
			}
			int version = BitConverter.ToUInt16(h, 0);
			int count = BitConverter.ToUInt16(h, 2);
			uint nowSecs = BitConverter.ToUInt32(h, 4);
			int msgSize = BitConverter.ToUInt16(h, 8);
			DateTime readAt = DateTime.Now;
			List<DataMsg> list = new List<DataMsg>();
			for (int i = 0; i < count; i++)
			{
				byte[] d = Read(t, (uint)i, msgSize);
				if ((d == null) || (d.Length < 101))
				{
					break;
				}
				list.Add(Parse(d, nowSecs, readAt, version));
			}
			return list;
		}

		static DataMsg Parse(byte[] d, uint nowSecs, DateTime readAt, int version)
		{
			DataMsg m = new DataMsg();
			m.Src = BitConverter.ToUInt32(d, 0);
			m.Dst = BitConverter.ToUInt32(d, 4);
			uint secs = BitConverter.ToUInt32(d, 8);
			m.Lat5 = BitConverter.ToInt32(d, 12);
			m.Lon5 = BitConverter.ToInt32(d, 16);
			m.IpSrc = BitConverter.ToUInt32(d, 20);
			m.IpDst = BitConverter.ToUInt32(d, 24);
			m.Port = BitConverter.ToUInt16(d, 28);
			m.Len = BitConverter.ToUInt16(d, 30);
			m.Kind = d[32];
			m.Flags = d[33];
			m.Slot = d[34];
			m.Sap = d[35];
			m.Cc = d[36];
			Array.Copy(d, 37, m.Head, 0, 64);
			// version >= 2: the data packet format is in the last byte of the record (what used to be trailing padding)
			if ((version >= 2) && (d.Length >= 102))
			{
				m.Dpf = d[101];
			}
			m.When = readAt.AddSeconds(-Math.Max(0, (double)nowSecs - secs));
			return m;
		}
	}

	// A tiny offline map: all LRRP points plotted relative to each other, auto-scaled, the selected one highlighted.
	public class MiniMap : Panel
	{
		public List<DataMsg> Points = new List<DataMsg>();
		public DataMsg Selected;

		public MiniMap()
		{
			DoubleBuffered = true;
			BackColor = Color.FromArgb(246, 248, 250);
			BorderStyle = BorderStyle.FixedSingle;
		}

		protected override void OnPaint(PaintEventArgs e)
		{
			base.OnPaint(e);
			Graphics g = e.Graphics;
			g.SmoothingMode = SmoothingMode.AntiAlias;
			List<DataMsg> pts = Points.FindAll(p => p.HasPos);
			if (pts.Count == 0)
			{
				g.DrawString("No positions", Font, Brushes.Gray, 8, 8);
				return;
			}
			double minLat = double.MaxValue, maxLat = double.MinValue, minLon = double.MaxValue, maxLon = double.MinValue;
			foreach (DataMsg p in pts)
			{
				minLat = Math.Min(minLat, p.Lat); maxLat = Math.Max(maxLat, p.Lat);
				minLon = Math.Min(minLon, p.Lon); maxLon = Math.Max(maxLon, p.Lon);
			}
			double spanLat = Math.Max(maxLat - minLat, 0.0005);
			double spanLon = Math.Max(maxLon - minLon, 0.0005);
			int pad = 28;
			int w = Width - 2 * pad, h = Height - 2 * pad;
			Func<DataMsg, PointF> map = p => new PointF(
				pad + (float)((p.Lon - minLon) / spanLon * w),
				pad + (float)((maxLat - p.Lat) / spanLat * h));

			// scale hint (km across)
			double km = spanLon * 111.195 * Math.Cos(((minLat + maxLat) / 2) * Math.PI / 180);
			g.DrawString("~" + (km < 10 ? km.ToString("0.0") : km.ToString("0")) + " km wide", Font, Brushes.Gray, 6, Height - 20);

			foreach (DataMsg p in pts)
			{
				PointF pt = map(p);
				bool sel = (p == Selected);
				using (Brush b = new SolidBrush(sel ? Color.FromArgb(0, 120, 215) : Color.FromArgb(220, 60, 60)))
				{
					float r = sel ? 7 : 5;
					g.FillEllipse(b, pt.X - r, pt.Y - r, 2 * r, 2 * r);
				}
				g.DrawString(p.Src.ToString(), Font, Brushes.Black, pt.X + 7, pt.Y - 7);
			}
		}
	}

	public class DataPanel : Panel
	{
		readonly Func<ITransport> getConn;
		readonly Action<string> status;
		DataGridView grid;
		OsmMap mapView;
		TextBox hexBox;
		Button readBtn, mapBtn, csvBtn;
		List<DataMsg> msgs = new List<DataMsg>();

		static readonly string[] Cols = { "Time", "From (ID)", "To", "Type", "SAP", "DPF", "Coordinates", "Info", "CC", "TS" };

		public DataPanel(Func<ITransport> getConn, Action<string> status)
		{
			this.getConn = getConn;
			this.status = status;
			Dock = DockStyle.Fill;
			BackColor = Color.White;

			FlowLayoutPanel bar = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 42, Padding = new Padding(8, 6, 8, 4) };
			readBtn = Btn("Read data", true);
			mapBtn = Btn("Open in map", false);
			csvBtn = Btn("Save CSV", false);
			readBtn.Click += delegate { Load(); };
			mapBtn.Click += delegate { OpenInBrowser(); };
			csvBtn.Click += delegate { SaveCsv(); };
			bar.Controls.AddRange(new Control[] { readBtn, mapBtn, csvBtn });

			SplitContainer split = new SplitContainer { Dock = DockStyle.Fill, Orientation = Orientation.Horizontal };

			grid = new DataGridView
			{
				Dock = DockStyle.Fill, ReadOnly = true, AllowUserToAddRows = false, RowHeadersVisible = false,
				SelectionMode = DataGridViewSelectionMode.FullRowSelect, AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill,
				BackgroundColor = Color.White, BorderStyle = BorderStyle.None, EnableHeadersVisualStyles = false,
				ColumnHeadersHeight = 30, ColumnHeadersHeightSizeMode = DataGridViewColumnHeadersHeightSizeMode.DisableResizing
			};
			grid.ColumnHeadersDefaultCellStyle.BackColor = Color.FromArgb(243, 246, 250);
			grid.ColumnHeadersDefaultCellStyle.Font = new Font("Segoe UI Semibold", 9.5f);
			grid.RowTemplate.Height = 25;
			int[] weights = { 120, 80, 70, 55, 110, 110, 105, 130, 32, 35 };
			for (int i = 0; i < Cols.Length; i++)
			{
				grid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = Cols[i], FillWeight = weights[i] });
			}
			grid.SelectionChanged += delegate { SelectionChanged(); };
			grid.CellDoubleClick += delegate { OpenInBrowser(); };

			mapView = new OsmMap { Dock = DockStyle.Fill, Visible = false };
			hexBox = new TextBox
			{
				Dock = DockStyle.Fill, Multiline = true, ReadOnly = true, WordWrap = false,
				ScrollBars = ScrollBars.Both, Font = new Font("Consolas", 9.5f), BackColor = Color.FromArgb(250, 250, 250)
			};

			split.Panel1.Controls.Add(grid);
			split.Panel2.Controls.Add(mapView);
			split.Panel2.Controls.Add(hexBox);

			Controls.Add(split);
			Controls.Add(bar);
			// set the split once the panel has a real size (doing it in the ctor throws, the width/height are still tiny)
			bool splitDone = false;
			split.SizeChanged += delegate
			{
				if (!splitDone && (split.Height > 260))
				{
					try { split.Panel2MinSize = 120; split.SplitterDistance = split.Height - 190; splitDone = true; } catch (Exception) { }
				}
			};
			SetEnabled();
		}

		Button Btn(string text, bool primary)
		{
			Button b = new Button { Text = text, Size = new Size(text.Length > 11 ? 140 : 120, 30), FlatStyle = FlatStyle.Flat, Cursor = Cursors.Hand };
			b.FlatAppearance.BorderColor = primary ? Color.FromArgb(0, 120, 215) : Color.FromArgb(200, 200, 200);
			b.BackColor = primary ? Color.FromArgb(0, 120, 215) : Color.White;
			b.ForeColor = primary ? Color.White : Color.Black;
			return b;
		}

		public void SetEnabled()
		{
			bool on = (getConn() != null);
			readBtn.Enabled = on;
			DataMsg sel = Current();
			mapBtn.Enabled = (sel != null) && sel.HasPos;
			csvBtn.Enabled = (msgs.Count > 0);
		}

		DataMsg Current()
		{
			if ((grid.CurrentRow == null) || (grid.CurrentRow.Index < 0) || (grid.CurrentRow.Index >= msgs.Count))
			{
				return null;
			}
			return (DataMsg)grid.CurrentRow.Tag;
		}

		void SelectionChanged()
		{
			DataMsg m = Current();
			bool showMap = (m != null) && m.HasPos;// a position = LRRP: show the map; otherwise the hex / ASCII

			mapView.Selected = m;
			mapView.Visible = showMap;
			hexBox.Visible = !showMap;
			if (!showMap)
			{
				hexBox.Text = (m != null) ? m.HexDump() : "";
				hexBox.Select(0, 0);
			}
			else
			{
				mapView.Recenter();
				mapView.Invalidate();
			}
			SetEnabled();
		}

		void Load()
		{
			ITransport t = getConn();
			if (t == null)
			{
				return;
			}
			Cursor = Cursors.WaitCursor;
			try
			{
				status("Reading data log...");
				msgs = DataProtocol.ReadLog(t);
				Fill();
				int pos = msgs.FindAll(m => m.HasPos).Count;
				status("Read " + msgs.Count + " messages, of which " + pos + " with a position.");
			}
			catch (Exception ex)
			{
				MessageBox.Show(this, ex.Message, "Reading from radio", MessageBoxButtons.OK, MessageBoxIcon.Warning);
				status("Read failed: " + ex.Message);
			}
			finally
			{
				Cursor = Cursors.Default;
				SetEnabled();
			}
		}

		void Fill()
		{
			grid.Rows.Clear();
			foreach (DataMsg m in msgs)
			{
				int i = grid.Rows.Add(Row(m));
				grid.Rows[i].Tag = m;
				if (m.HasPos)
				{
					grid.Rows[i].Cells[4].Style.ForeColor = Color.FromArgb(0, 110, 60);
				}
			}
			mapView.Points = msgs;
			mapView.Selected = null;
			mapView.AutoFit = true;
			mapView.Recenter();
			mapView.Invalidate();
			SelectionChanged();// set the bottom view (map or hex) for the first row
		}

		string[] Row(DataMsg m)
		{
			return new string[] {
				m.When.ToString("yyyy-MM-dd HH:mm:ss"),
				m.Src.ToString(),
				(m.Group ? "TG" : "") + m.Dst,
				m.TypeName(),
				m.SapName(),
				m.DpfName(),
				m.HasPos ? (m.Lat.ToString("0.00000", CultureInfo.InvariantCulture) + " " + m.Lon.ToString("0.00000", CultureInfo.InvariantCulture)) : "",
				m.Info(),
				m.Cc.ToString(),
				(m.Slot < 2) ? ("TS" + (m.Slot + 1)) : "-"
			};
		}

		void OpenInBrowser()
		{
			DataMsg m = Current();
			if ((m == null) || !m.HasPos)
			{
				return;
			}
			string la = m.Lat.ToString("0.00000", CultureInfo.InvariantCulture);
			string lo = m.Lon.ToString("0.00000", CultureInfo.InvariantCulture);
			string url = "https://www.openstreetmap.org/?mlat=" + la + "&mlon=" + lo + "#map=16/" + la + "/" + lo;
			try
			{
				Process.Start(url);
			}
			catch (Exception ex)
			{
				MessageBox.Show(this, "Could not open the browser:\n" + ex.Message + "\n\n" + url, "Map", MessageBoxButtons.OK, MessageBoxIcon.Warning);
			}
		}

		void SaveCsv()
		{
			if (msgs.Count == 0)
			{
				return;
			}
			using (SaveFileDialog d = new SaveFileDialog())
			{
				d.FileName = "dmr_data_" + DateTime.Now.ToString("yyyyMMdd_HHmmss") + ".csv";
				d.Filter = "CSV (*.csv)|*.csv";
				if (d.ShowDialog(this) != DialogResult.OK)
				{
					return;
				}
				StringBuilder sb = new StringBuilder();
				sb.AppendLine(string.Join(";", Cols) + ";Lat;Lon");
				foreach (DataMsg m in msgs)
				{
					string[] r = Row(m);
					sb.AppendLine(string.Join(";", r) + ";" +
						(m.HasPos ? m.Lat.ToString("0.00000", CultureInfo.InvariantCulture) : "") + ";" +
						(m.HasPos ? m.Lon.ToString("0.00000", CultureInfo.InvariantCulture) : ""));
				}
				File.WriteAllText(d.FileName, sb.ToString(), new UTF8Encoding(true));
				status("Saved: " + d.FileName);
			}
		}

		// self test
		public void ShowDemo(List<DataMsg> list)
		{
			msgs = list;
			Fill();
			// for the self test screenshot: select the first non-position (TMS) row so the hex view shows
			for (int i = 0; i < msgs.Count; i++)
			{
				if (!msgs[i].HasPos)
				{
					grid.ClearSelection();
					grid.Rows[i].Selected = true;
					grid.CurrentCell = grid.Rows[i].Cells[0];
					break;
				}
			}
			SetEnabled();
		}
	}
}

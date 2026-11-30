// "Encryption" tab of the DMR Heard Log app: the radio's 5 ARC4 keys and which key each channel sends with.
// The table is dmrCryptoConfig_t in application/include/functions/dmrPrivacy.h (USB areas 0x52 / 0x53 / 0x54).
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Windows.Forms;

namespace HeardLog
{
	public class CryptoConfig
	{
		public const int Keys = 5;
		public const int Channels = 1024;
		public const int Size = 1144;
		public const int OffKeys = 12;
		public const int KeySize = 20;
		public const int OffChan = OffKeys + (Keys * KeySize);// 112
		public const int OffVfo = OffChan + Channels;// 1136
		public const int OffSum = 1140;

		public byte[] Raw = new byte[Size];

		public byte[] Key(int i) { byte[] k = new byte[5]; Array.Copy(Raw, OffKeys + (i * KeySize), k, 0, 5); return k; }
		public void SetKey(int i, byte[] k) { Array.Copy(k, 0, Raw, OffKeys + (i * KeySize), 5); }
		public byte Kid(int i) { return Raw[OffKeys + (i * KeySize) + 5]; }
		public void SetKid(int i, byte v) { Raw[OffKeys + (i * KeySize) + 5] = v; }
		public bool Used(int i) { return Raw[OffKeys + (i * KeySize) + 6] != 0; }
		public void SetUsed(int i, bool v) { Raw[OffKeys + (i * KeySize) + 6] = (byte)(v ? 1 : 0); }
		public string Name(int i) { return Encoding.ASCII.GetString(Raw, OffKeys + (i * KeySize) + 8, 12).TrimEnd('\0', ' '); }
		public void SetName(int i, string s)
		{
			byte[] b = Encoding.ASCII.GetBytes((s ?? "").Length > 12 ? s.Substring(0, 12) : (s ?? ""));
			Array.Clear(Raw, OffKeys + (i * KeySize) + 8, 12);
			Array.Copy(b, 0, Raw, OffKeys + (i * KeySize) + 8, b.Length);
		}
		public int ChanKey(int ch) { return Raw[OffChan + ch - 1]; }// ch 1..1024
		public void SetChanKey(int ch, int slot) { Raw[OffChan + ch - 1] = (byte)slot; }
		public int VfoKey(int v) { return Raw[OffVfo + v]; }
		public void SetVfoKey(int v, int slot) { Raw[OffVfo + v] = (byte)slot; }
	}

	public class ChannelInfo
	{
		public int Number;
		public string Name;
		public double RxMHz;
		public bool Digital;
	}

	public static class CryptoProtocol
	{
		const byte AreaTable = 0x52;
		const byte AreaSave = 0x53;
		const byte AreaChannel = 0x54;
		const int Chunk = 32;

		static byte[] Read(ITransport t, byte area, uint address, int length)
		{
			byte[] q = { (byte)'R', area, (byte)(address >> 24), (byte)(address >> 16), (byte)(address >> 8), (byte)address, (byte)(length >> 8), (byte)length };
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
				throw new IOException("Unexpected reply from the radio.");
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

		static void Write(ITransport t, byte area, uint address, byte[] data, int offset, int length)
		{
			byte[] q = new byte[8 + length];
			q[0] = (byte)'X';
			q[1] = area;
			q[2] = (byte)(address >> 24);
			q[3] = (byte)(address >> 16);
			q[4] = (byte)(address >> 8);
			q[5] = (byte)address;
			q[6] = (byte)(length >> 8);
			q[7] = (byte)length;
			if (length > 0)
			{
				Array.Copy(data, offset, q, 8, length);
			}
			t.Write(q);
			byte[] r = t.Read(2);
			if ((r.Length < 1) || (r[0] != (byte)'X'))
			{
				throw new IOException("The radio refused the write. Does it have firmware with keys and is it not in hotspot mode?");
			}
		}

		public static CryptoConfig ReadConfig(ITransport t)
		{
			CryptoConfig c = new CryptoConfig();
			for (int off = 0; off < CryptoConfig.Size; off += Chunk)
			{
				int n = Math.Min(Chunk, CryptoConfig.Size - off);
				byte[] d = Read(t, AreaTable, (uint)off, n);
				if (d == null)
				{
					throw new IOException("The radio has no key table. Flash firmware with this feature.");
				}
				Array.Copy(d, 0, c.Raw, off, Math.Min(n, d.Length));
			}
			if (BitConverter.ToUInt32(c.Raw, 0) != 0x4B524D44U)
			{
				throw new IOException("The key table in the radio has an unknown format.");
			}
			return c;
		}

		public static void WriteConfig(ITransport t, CryptoConfig c)
		{
			for (int off = CryptoConfig.OffKeys; off < CryptoConfig.OffSum; off += Chunk)
			{
				Write(t, AreaTable, (uint)off, c.Raw, off, Math.Min(Chunk, CryptoConfig.OffSum - off));
			}
			Write(t, AreaSave, 0, null, 0, 0);
		}

		public static List<ChannelInfo> ReadChannels(ITransport t, Action<int> progress)
		{
			List<ChannelInfo> list = new List<ChannelInfo>();
			for (int ch = 1; ch <= CryptoConfig.Channels; ch++)
			{
				byte[] d = Read(t, AreaChannel, (uint)ch, 28);
				if ((d != null) && (d.Length >= 28) && (d[0] != 0))
				{
					list.Add(new ChannelInfo
					{
						Number = ch,
						Digital = (d[1] == 2),
						RxMHz = BitConverter.ToUInt32(d, 4) / 100000.0,
						Name = Encoding.GetEncoding(1252).GetString(d, 12, 16).TrimEnd('\0', ' ', '\xff')
					});
				}
				if ((progress != null) && ((ch % 32) == 0))
				{
					progress(ch);
				}
			}
			return list;
		}
	}

	public class CryptoPanel : Panel
	{
		readonly Func<ITransport> getConn;
		readonly Action<string> status;
		DataGridView keyGrid, chanGrid;
		Button readBtn, writeBtn;
		CheckBox onlyDmr;
		CryptoConfig cfg;
		List<ChannelInfo> channels = new List<ChannelInfo>();
		bool filling;

		public CryptoPanel(Func<ITransport> getConn, Action<string> status)
		{
			this.getConn = getConn;
			this.status = status;
			Dock = DockStyle.Fill;
			BackColor = Color.White;
			Padding = new Padding(10);

			FlowLayoutPanel bar = new FlowLayoutPanel { Dock = DockStyle.Top, Height = 42, Padding = new Padding(0, 4, 0, 0) };
			readBtn = new Button { Text = "Read from radio", Size = new Size(130, 30), FlatStyle = FlatStyle.Flat };
			writeBtn = new Button { Text = "Write to radio", Size = new Size(140, 30), FlatStyle = FlatStyle.Flat, BackColor = Color.FromArgb(0, 120, 215), ForeColor = Color.White };
			onlyDmr = new CheckBox { Text = "DMR channels only", Checked = true, AutoSize = true, Margin = new Padding(16, 8, 0, 0) };
			Label warn = new Label
			{
				AutoSize = true, Margin = new Padding(16, 9, 0, 0), ForeColor = Color.DimGray,
				Text = "Do not use encrypted transmit on amateur radio bands."
			};
			readBtn.Click += delegate { Load(); };
			writeBtn.Click += delegate { Upload(); };
			onlyDmr.CheckedChanged += delegate { FillChannels(); };
			bar.Controls.AddRange(new Control[] { readBtn, writeBtn, onlyDmr, warn });

			Label kl = new Label { Text = "Keys (ARC4 40 bit = 10 hex chars, KID 0-255)", Dock = DockStyle.Top, Height = 24, Font = new Font("Segoe UI Semibold", 10f), Padding = new Padding(0, 6, 0, 0) };
			keyGrid = MakeGrid();
			keyGrid.Dock = DockStyle.Top;
			keyGrid.Height = 32 + (5 * 26) + 2;
			keyGrid.ReadOnly = false;
			keyGrid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "#", ReadOnly = true, FillWeight = 20 });
			keyGrid.Columns.Add(new DataGridViewCheckBoxColumn { HeaderText = "Use", FillWeight = 35 });
			keyGrid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "Name", FillWeight = 110, MaxInputLength = 12 });
			keyGrid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "Key (hex)", FillWeight = 120, MaxInputLength = 10 });
			keyGrid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "KID", FillWeight = 40, MaxInputLength = 3 });
			keyGrid.Columns[3].DefaultCellStyle.Font = new Font("Consolas", 10f);
			keyGrid.CellValidating += KeyCellValidating;
			keyGrid.CellEndEdit += delegate { FillChannels(); };

			Label cl = new Label { Text = "Key for each channel (\"-\" = no encryption)", Dock = DockStyle.Top, Height = 30, Font = new Font("Segoe UI Semibold", 10f), Padding = new Padding(0, 10, 0, 0) };
			chanGrid = MakeGrid();
			chanGrid.Dock = DockStyle.Fill;
			chanGrid.ReadOnly = false;
			chanGrid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "Channel", ReadOnly = true, FillWeight = 40 });
			chanGrid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "Name", ReadOnly = true, FillWeight = 120 });
			chanGrid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "RX MHz", ReadOnly = true, FillWeight = 70 });
			chanGrid.Columns.Add(new DataGridViewTextBoxColumn { HeaderText = "Mode", ReadOnly = true, FillWeight = 40 });
			chanGrid.Columns.Add(new DataGridViewComboBoxColumn { HeaderText = "Key", FillWeight = 110, FlatStyle = FlatStyle.Flat });
			chanGrid.Columns[2].DefaultCellStyle.Font = new Font("Consolas", 10f);
			chanGrid.CurrentCellDirtyStateChanged += delegate { if (chanGrid.IsCurrentCellDirty) { chanGrid.CommitEdit(DataGridViewDataErrorContexts.Commit); } };
			chanGrid.CellValueChanged += ChanValueChanged;
			chanGrid.DataError += delegate(object s, DataGridViewDataErrorEventArgs e) { e.ThrowException = false; };

			Controls.Add(chanGrid);
			Controls.Add(cl);
			Controls.Add(keyGrid);
			Controls.Add(kl);
			Controls.Add(bar);
			SetEnabled();
		}

		static DataGridView MakeGrid()
		{
			DataGridView g = new DataGridView
			{
				AllowUserToAddRows = false, AllowUserToDeleteRows = false, AllowUserToResizeRows = false, RowHeadersVisible = false,
				SelectionMode = DataGridViewSelectionMode.CellSelect, AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill,
				BackgroundColor = Color.White, BorderStyle = BorderStyle.FixedSingle, EnableHeadersVisualStyles = false,
				ColumnHeadersHeight = 30, ColumnHeadersHeightSizeMode = DataGridViewColumnHeadersHeightSizeMode.DisableResizing,
				GridColor = Color.FromArgb(230, 230, 230), EditMode = DataGridViewEditMode.EditOnEnter
			};
			g.ColumnHeadersDefaultCellStyle.BackColor = Color.FromArgb(243, 246, 250);
			g.ColumnHeadersDefaultCellStyle.Font = new Font("Segoe UI Semibold", 9.5f);
			g.RowTemplate.Height = 26;
			return g;
		}

		public void SetEnabled()
		{
			bool on = (getConn() != null);
			readBtn.Enabled = on;
			writeBtn.Enabled = on && (cfg != null);
			keyGrid.Enabled = chanGrid.Enabled = (cfg != null);
		}

		static bool ParseHexKey(string s, out byte[] key)
		{
			key = new byte[5];
			s = (s ?? "").Trim().Replace(" ", "").Replace(":", "");
			if (s.Length != 10)
			{
				return false;
			}
			for (int i = 0; i < 5; i++)
			{
				if (!byte.TryParse(s.Substring(i * 2, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture, out key[i]))
				{
					return false;
				}
			}
			return true;
		}

		void KeyCellValidating(object sender, DataGridViewCellValidatingEventArgs e)
		{
			string v = Convert.ToString(e.FormattedValue);
			byte[] k;
			int kid;

			if ((e.ColumnIndex == 3) && (v.Trim().Length > 0) && !ParseHexKey(v, out k))
			{
				keyGrid.Rows[e.RowIndex].ErrorText = "The key must be 10 hex chars (0-9, A-F)";
				e.Cancel = true;
			}
			else if ((e.ColumnIndex == 4) && (!int.TryParse(v, out kid) || (kid < 0) || (kid > 255)))
			{
				keyGrid.Rows[e.RowIndex].ErrorText = "KID is a number 0 - 255";
				e.Cancel = true;
			}
			else
			{
				keyGrid.Rows[e.RowIndex].ErrorText = "";
			}
		}

		// key grid -> cfg (false if something is not valid)
		bool KeysFromGrid()
		{
			for (int i = 0; i < CryptoConfig.Keys; i++)
			{
				DataGridViewRow r = keyGrid.Rows[i];
				bool used = Convert.ToBoolean(r.Cells[1].Value ?? false);
				string hex = Convert.ToString(r.Cells[3].Value);
				byte[] k;
				int kid;

				if (used && !ParseHexKey(hex, out k))
				{
					MessageBox.Show(this, "Key " + (i + 1) + " is on but has no valid 10 hex chars.", "Keys", MessageBoxButtons.OK, MessageBoxIcon.Warning);
					return false;
				}
				if (!ParseHexKey(hex, out k))
				{
					k = new byte[5];
				}
				if (!int.TryParse(Convert.ToString(r.Cells[4].Value), out kid) || (kid < 0) || (kid > 255))
				{
					kid = i + 1;
				}
				cfg.SetUsed(i, used);
				cfg.SetKey(i, k);
				cfg.SetKid(i, (byte)kid);
				cfg.SetName(i, Convert.ToString(r.Cells[2].Value));
			}
			return true;
		}

		List<string> KeyChoices()
		{
			List<string> l = new List<string> { "-" };
			for (int i = 0; i < CryptoConfig.Keys; i++)
			{
				DataGridViewRow r = keyGrid.Rows[i];
				string name = Convert.ToString(r.Cells[2].Value);
				l.Add((i + 1) + ": " + (name.Length > 0 ? name : ("Key " + (i + 1))));
			}
			return l;
		}

		void FillKeys()
		{
			keyGrid.Rows.Clear();
			for (int i = 0; i < CryptoConfig.Keys; i++)
			{
				byte[] k = cfg.Key(i);
				keyGrid.Rows.Add((i + 1).ToString(), cfg.Used(i), cfg.Name(i), cfg.Used(i) || k.Any(b => b != 0) ? BitConverter.ToString(k).Replace("-", "") : "", cfg.Kid(i).ToString());
			}
		}

		void FillChannels()
		{
			if (cfg == null)
			{
				return;
			}
			filling = true;
			List<string> choices = KeyChoices();
			DataGridViewComboBoxColumn col = (DataGridViewComboBoxColumn)chanGrid.Columns[4];
			col.Items.Clear();
			col.Items.AddRange(choices.ToArray());
			chanGrid.Rows.Clear();
			chanGrid.Rows.Add("VFO A", "", "", "", choices[Math.Min(cfg.VfoKey(0), 5)]);
			chanGrid.Rows.Add("VFO B", "", "", "", choices[Math.Min(cfg.VfoKey(1), 5)]);
			foreach (ChannelInfo c in channels)
			{
				if (onlyDmr.Checked && !c.Digital)
				{
					continue;
				}
				int i = chanGrid.Rows.Add(c.Number.ToString(), c.Name, c.RxMHz.ToString("0.00000", CultureInfo.InvariantCulture), c.Digital ? "DMR" : "FM",
						choices[Math.Min(cfg.ChanKey(c.Number), 5)]);
				chanGrid.Rows[i].Tag = c.Number;
			}
			chanGrid.Rows[0].Tag = -1;
			chanGrid.Rows[1].Tag = -2;
			filling = false;
		}

		void ChanValueChanged(object sender, DataGridViewCellEventArgs e)
		{
			if (filling || (cfg == null) || (e.RowIndex < 0) || (e.ColumnIndex != 4))
			{
				return;
			}
			string v = Convert.ToString(chanGrid.Rows[e.RowIndex].Cells[4].Value);
			int slot = (v.StartsWith("-") || (v.Length == 0)) ? 0 : (v[0] - '0');
			int tag = (int)chanGrid.Rows[e.RowIndex].Tag;
			if (tag == -1)
			{
				cfg.SetVfoKey(0, slot);
			}
			else if (tag == -2)
			{
				cfg.SetVfoKey(1, slot);
			}
			else
			{
				cfg.SetChanKey(tag, slot);
			}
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
				status("Reading keys...");
				cfg = CryptoProtocol.ReadConfig(t);
				FillKeys();
				channels = CryptoProtocol.ReadChannels(t, delegate(int ch) { status("Reading channels... " + ch + " / 1024"); Application.DoEvents(); });
				FillChannels();
				status("Read: 5 keys, " + channels.Count + " channels.");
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

		void Upload()
		{
			ITransport t = getConn();
			if ((t == null) || (cfg == null))
			{
				return;
			}
			keyGrid.EndEdit();
			chanGrid.EndEdit();
			if (!KeysFromGrid())
			{
				return;
			}
			Cursor = Cursors.WaitCursor;
			try
			{
				status("Writing to radio...");
				CryptoProtocol.WriteConfig(t, cfg);
				CryptoConfig check = CryptoProtocol.ReadConfig(t);
				bool same = true;
				for (int i = CryptoConfig.OffKeys; i < CryptoConfig.OffSum; i++)
				{
					same &= (check.Raw[i] == cfg.Raw[i]);
				}
				status(same ? "Written and verified." : "Written, but the read-back does not match!");
				if (!same)
				{
					MessageBox.Show(this, "The read-back from the radio does not match what was written.", "Write", MessageBoxButtons.OK, MessageBoxIcon.Warning);
				}
			}
			catch (Exception ex)
			{
				MessageBox.Show(this, ex.Message, "Write to radio", MessageBoxButtons.OK, MessageBoxIcon.Warning);
				status("Write failed: " + ex.Message);
			}
			finally
			{
				Cursor = Cursors.Default;
			}
		}

		// self test
		public void ShowDemo(CryptoConfig c, List<ChannelInfo> ch)
		{
			cfg = c;
			channels = ch;
			FillKeys();
			FillChannels();
			SetEnabled();
		}
	}
}

// A real slippy map for the Data tab: OpenStreetMap raster tiles drawn behind the LRRP points. Tiles are fetched over
// HTTPS from tile.openstreetmap.org (needs internet), cached in memory and on disk. No external library.
using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Globalization;
using System.IO;
using System.Net;
using System.Threading;
using System.Windows.Forms;

namespace HeardLog
{
	public class OsmMap : Panel
	{
		public List<DataMsg> Points = new List<DataMsg>();
		public DataMsg Selected;

		int zoom = 13;
		double centerLat = 50, centerLon = 15;
		readonly Dictionary<string, Image> cache = new Dictionary<string, Image>();
		readonly HashSet<string> loading = new HashSet<string>();
		readonly string cacheDir;
		bool online = true;
		public bool AutoFit = true;// zoom/pan to fit the points; a wheel or drag turns it off
		bool dragging;
		Point dragLast;

		const int TILE = 256;

		public OsmMap()
		{
			DoubleBuffered = true;
			BackColor = Color.FromArgb(233, 239, 243);
			BorderStyle = BorderStyle.FixedSingle;
			cacheDir = Path.Combine(Path.GetTempPath(), "heardlog_tiles");
			try { Directory.CreateDirectory(cacheDir); } catch (Exception) { }
			try { ServicePointManager.SecurityProtocol |= (SecurityProtocolType)3072; } catch (Exception) { }// TLS 1.2

			SetStyle(ControlStyles.Selectable, true);
			TabStop = false;
			MouseEnter += delegate { if (CanFocus) { Focus(); } };
			MouseWheel += OnWheel;
			MouseDown += delegate(object s2, MouseEventArgs ev) { if (ev.Button == MouseButtons.Left) { dragging = true; dragLast = ev.Location; Focus(); } };
			MouseUp += delegate { dragging = false; };
			MouseMove += OnDrag;
			MouseDoubleClick += delegate { AutoFit = true; Recenter(); Invalidate(); };
		}

		// screen pixel -> lat / lon
		double PixelLon(double worldX)
		{
			return worldX / (TILE * (1 << zoom)) * 360.0 - 180.0;
		}

		double PixelLat(double worldY)
		{
			double y = worldY / (TILE * (1 << zoom));
			return Math.Atan(Math.Sinh(Math.PI * (1 - 2 * y))) * 180.0 / Math.PI;
		}

		void OnWheel(object sender, MouseEventArgs e)
		{
			if (Points.FindAll(p => p.HasPos).Count == 0)
			{
				return;
			}
			double originX = LonPix(centerLon, zoom) - Width / 2.0;
			double originY = LatPix(centerLat, zoom) - Height / 2.0;
			double lon = PixelLon(originX + e.X), lat = PixelLat(originY + e.Y);

			int nz = zoom + ((e.Delta > 0) ? 1 : -1);
			if (nz < 2) { nz = 2; }
			if (nz > 18) { nz = 18; }
			if (nz == zoom) { return; }
			zoom = nz;
			AutoFit = false;

			// keep the point under the cursor in place
			double wantOriginX = LonPix(lon, zoom) - e.X;
			double wantOriginY = LatPix(lat, zoom) - e.Y;
			centerLon = PixelLon(wantOriginX + Width / 2.0);
			centerLat = PixelLat(wantOriginY + Height / 2.0);
			Invalidate();
		}

		void OnDrag(object sender, MouseEventArgs e)
		{
			if (!dragging)
			{
				return;
			}
			AutoFit = false;
			double originX = LonPix(centerLon, zoom) - Width / 2.0 - (e.X - dragLast.X);
			double originY = LatPix(centerLat, zoom) - Height / 2.0 - (e.Y - dragLast.Y);
			centerLon = PixelLon(originX + Width / 2.0);
			centerLat = PixelLat(originY + Height / 2.0);
			dragLast = e.Location;
			Invalidate();
		}

		// pick the centre and a zoom that fits all the points (the selected one centred when there is one)
		public void Recenter()
		{
			if (!AutoFit)
			{
				return;
			}
			List<DataMsg> pts = Points.FindAll(p => p.HasPos);
			if (pts.Count == 0)
			{
				return;
			}
			double minLat = 90, maxLat = -90, minLon = 180, maxLon = -180;
			foreach (DataMsg p in pts)
			{
				minLat = Math.Min(minLat, p.Lat); maxLat = Math.Max(maxLat, p.Lat);
				minLon = Math.Min(minLon, p.Lon); maxLon = Math.Max(maxLon, p.Lon);
			}
			if (Selected != null && Selected.HasPos)
			{
				centerLat = Selected.Lat; centerLon = Selected.Lon;
			}
			else
			{
				centerLat = (minLat + maxLat) / 2; centerLon = (minLon + maxLon) / 2;
			}

			int w = Math.Max(Width, 100), h = Math.Max(Height, 100);

			// show the points plus about a 10 km margin all around
			const double marginKm = 10.0;
			double marginLat = marginKm / 111.195;
			double cosLat = Math.Max(0.1, Math.Cos(centerLat * Math.PI / 180.0));
			double marginLon = marginLat / cosLat;
			double loLat = minLat - marginLat, hiLat = maxLat + marginLat;
			double loLon = minLon - marginLon, hiLon = maxLon + marginLon;

			int z = 17;
			while (z > 2)
			{
				double sx = (hiLon - loLon) / 360.0 * TILE * (1 << z);
				double sy = Math.Abs(LatPix(loLat, z) - LatPix(hiLat, z));
				if ((sx <= w) && (sy <= h))
				{
					break;
				}
				z--;
			}
			zoom = z;
		}

		static double LatPix(double lat, int z)
		{
			double r = lat * Math.PI / 180.0;
			double y = (1 - Math.Log(Math.Tan(r) + 1 / Math.Cos(r)) / Math.PI) / 2;
			return y * TILE * (1 << z);
		}

		static double LonPix(double lon, int z)
		{
			return (lon + 180.0) / 360.0 * TILE * (1 << z);
		}

		protected override void OnPaint(PaintEventArgs e)
		{
			base.OnPaint(e);
			Graphics g = e.Graphics;
			List<DataMsg> pts = Points.FindAll(p => p.HasPos);
			if (pts.Count == 0)
			{
				g.DrawString("No positions", Font, Brushes.Gray, 8, 8);
				return;
			}

			// where the centre sits, in world pixels, and the top-left of the view
			double cx = LonPix(centerLon, zoom), cy = LatPix(centerLat, zoom);
			double originX = cx - Width / 2.0, originY = cy - Height / 2.0;
			int n = 1 << zoom;

			int tx0 = (int)Math.Floor(originX / TILE), tx1 = (int)Math.Floor((originX + Width) / TILE);
			int ty0 = (int)Math.Floor(originY / TILE), ty1 = (int)Math.Floor((originY + Height) / TILE);
			bool anyTile = false;
			for (int tx = tx0; tx <= tx1; tx++)
			{
				for (int ty = ty0; ty <= ty1; ty++)
				{
					if ((tx < 0) || (ty < 0) || (tx >= n) || (ty >= n))
					{
						continue;
					}
					int px = (int)(tx * TILE - originX), py = (int)(ty * TILE - originY);
					string key = zoom + "/" + tx + "/" + ty;
					Image img;
					lock (cache)
					{
						cache.TryGetValue(key, out img);
					}
					if (img != null)
					{
						g.DrawImage(img, px, py, TILE, TILE);
						anyTile = true;
					}
					else
					{
						Fetch(zoom, tx, ty, key);
					}
				}
			}

			// the points
			g.SmoothingMode = SmoothingMode.AntiAlias;
			foreach (DataMsg p in pts)
			{
				float px = (float)(LonPix(p.Lon, zoom) - originX);
				float py = (float)(LatPix(p.Lat, zoom) - originY);
				bool sel = (p == Selected);
				using (Brush b = new SolidBrush(sel ? Color.FromArgb(0, 120, 215) : Color.FromArgb(220, 50, 50)))
				using (Pen pen = new Pen(Color.White, 2))
				{
					float r = sel ? 7 : 5;
					g.FillEllipse(b, px - r, py - r, 2 * r, 2 * r);
					g.DrawEllipse(pen, px - r, py - r, 2 * r, 2 * r);
				}
				using (Brush txt = new SolidBrush(Color.Black))
				using (Brush bg = new SolidBrush(Color.FromArgb(200, 255, 255, 255)))
				{
					string s = p.Src.ToString();
					SizeF sz = g.MeasureString(s, Font);
					g.FillRectangle(bg, px + 8, py - 8, sz.Width + 2, sz.Height);
					g.DrawString(s, Font, txt, px + 9, py - 8);
				}
			}

			if (!online)
			{
				g.DrawString("Map offline - points only", Font, Brushes.Firebrick, 6, Height - 20);
			}
			else if (!anyTile)
			{
				g.DrawString("Loading map...", Font, Brushes.Gray, 6, Height - 20);
			}
			g.DrawString("Wheel: zoom   Drag: pan   Double-click: reset", Font, Brushes.DimGray, 6, 4);
		}

		void Fetch(int z, int x, int y, string key)
		{
			lock (loading)
			{
				if (loading.Contains(key) || (loading.Count > 40))
				{
					return;
				}
				loading.Add(key);
			}
			ThreadPool.QueueUserWorkItem(delegate
			{
				Image img = null;
				string file = Path.Combine(cacheDir, z + "_" + x + "_" + y + ".png");
				try
				{
					if (File.Exists(file))
					{
						img = Image.FromFile(file);
					}
					else
					{
						HttpWebRequest req = (HttpWebRequest)WebRequest.Create("https://tile.openstreetmap.org/" + z + "/" + x + "/" + y + ".png");
						req.UserAgent = "OpenGD77-HeardLog/1.0 (personal radio tool)";
						req.Timeout = 8000;
						using (WebResponse resp = req.GetResponse())
						using (Stream st = resp.GetResponseStream())
						using (MemoryStream ms = new MemoryStream())
						{
							byte[] buf = new byte[8192];
							int r;
							while ((r = st.Read(buf, 0, buf.Length)) > 0)
							{
								ms.Write(buf, 0, r);
							}
							byte[] data = ms.ToArray();
							try { File.WriteAllBytes(file, data); } catch (Exception) { }
							img = Image.FromStream(new MemoryStream(data));
						}
						online = true;
					}
				}
				catch (Exception)
				{
					online = false;
				}
				if (img != null)
				{
					lock (cache)
					{
						cache[key] = img;
					}
				}
				lock (loading)
				{
					loading.Remove(key);
				}
				try
				{
					if (IsHandleCreated)
					{
						BeginInvoke((Action)Invalidate);
					}
				}
				catch (Exception)
				{
				}
			});
		}
	}
}

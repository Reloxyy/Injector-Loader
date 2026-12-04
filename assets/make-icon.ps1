# Generates assets\rlx.ico: 32bpp BMP entries, every size drawn at its own
# resolution so the mark stays crisp in the taskbar, Alt+Tab and the exe file.
# Run once; the .ico is checked in and the build only consumes it.

Add-Type -AssemblyName System.Drawing

$outDir = $PSScriptRoot
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$source = @"
using System;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Drawing.Text;
using System.IO;
using System.Collections.Generic;

public static class IcoBuilder {

    static Bitmap Render(int size) {
        Bitmap bmp = new Bitmap(size, size, PixelFormat.Format32bppArgb);
        using (Graphics g = Graphics.FromImage(bmp)) {
            g.SmoothingMode     = SmoothingMode.AntiAlias;
            g.TextRenderingHint = TextRenderingHint.AntiAliasGridFit;
            g.Clear(Color.Transparent);

            float pad    = size * 0.055f;
            float radius = size * 0.235f;
            RectangleF tile = new RectangleF(pad, pad, size - pad * 2f, size - pad * 2f);

            using (GraphicsPath path = RoundRect(tile, radius)) {
                using (LinearGradientBrush brush = new LinearGradientBrush(
                        new RectangleF(0f, 0f, size, size),
                        Color.FromArgb(255, 141, 108, 255),
                        Color.FromArgb(255, 74, 46, 214),
                        55f)) {
                    g.FillPath(brush, path);
                }
                using (Pen rim = new Pen(Color.FromArgb(90, 255, 255, 255), Math.Max(1f, size * 0.008f))) {
                    g.DrawPath(rim, path);
                }
            }

            float fontSize = size * 0.66f;
            Font font = new Font("Segoe UI", fontSize, FontStyle.Bold, GraphicsUnit.Pixel);
            using (StringFormat fmt = new StringFormat()) {
                fmt.Alignment     = StringAlignment.Center;
                fmt.LineAlignment = StringAlignment.Center;
                fmt.FormatFlags   = StringFormatFlags.NoWrap;

                RectangleF box = new RectangleF(0f, -size * 0.02f, size, size);
                using (SolidBrush ink = new SolidBrush(Color.FromArgb(255, 14, 15, 19))) {
                    g.DrawString("R", font, ink, box, fmt);
                }
            }
            font.Dispose();
        }
        return bmp;
    }

    static GraphicsPath RoundRect(RectangleF r, float radius) {
        GraphicsPath path = new GraphicsPath();
        float d = radius * 2f;
        path.AddArc(r.X, r.Y, d, d, 180f, 90f);
        path.AddArc(r.Right - d, r.Y, d, d, 270f, 90f);
        path.AddArc(r.Right - d, r.Bottom - d, d, d, 0f, 90f);
        path.AddArc(r.X, r.Bottom - d, d, d, 90f, 90f);
        path.CloseFigure();
        return path;
    }

    static byte[] EntryBytes(Bitmap bmp) {
        int size = bmp.Width;
        BitmapData data = bmp.LockBits(new Rectangle(0, 0, size, size),
                                       ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
        byte[] pixels = new byte[size * size * 4];
        for (int y = 0; y < size; ++y) {
            IntPtr row = new IntPtr(data.Scan0.ToInt64() + (long)y * data.Stride);
            System.Runtime.InteropServices.Marshal.Copy(row, pixels, y * size * 4, size * 4);
        }
        bmp.UnlockBits(data);

        int maskStride = ((size + 31) / 32) * 4;
        int maskBytes  = maskStride * size;

        MemoryStream buffer = new MemoryStream();
        BinaryWriter w = new BinaryWriter(buffer);

        w.Write(40);
        w.Write(size);
        w.Write(size * 2);
        w.Write((short)1);
        w.Write((short)32);
        w.Write(0);
        w.Write(size * size * 4 + maskBytes);
        w.Write(0); w.Write(0); w.Write(0); w.Write(0);

        for (int y = size - 1; y >= 0; --y) {
            for (int x = 0; x < size; ++x) {
                int i = (y * size + x) * 4;
                w.Write(pixels[i + 0]);
                w.Write(pixels[i + 1]);
                w.Write(pixels[i + 2]);
                w.Write(pixels[i + 3]);
            }
        }

        w.Write(new byte[maskBytes]);

        w.Flush();
        return buffer.ToArray();
    }

    public static void Write(int[] sizes, string path) {
        List<byte[]> entries = new List<byte[]>();
        List<int>    dims    = new List<int>();
        foreach (int size in sizes) {
            using (Bitmap bmp = Render(size)) {
                entries.Add(EntryBytes(bmp));
            }
            dims.Add(size);
        }

        using (FileStream file = new FileStream(path, FileMode.Create, FileAccess.Write))
        using (BinaryWriter w = new BinaryWriter(file)) {
            w.Write((short)0);
            w.Write((short)1);
            w.Write((short)sizes.Length);

            int offset = 6 + 16 * sizes.Length;
            for (int index = 0; index < sizes.Length; ++index) {
                int dim = dims[index];
                w.Write((byte)(dim >= 256 ? 0 : dim));
                w.Write((byte)(dim >= 256 ? 0 : dim));
                w.Write((byte)0);
                w.Write((byte)0);
                w.Write((short)1);
                w.Write((short)32);
                w.Write(entries[index].Length);
                w.Write(offset);
                offset += entries[index].Length;
            }

            foreach (byte[] entry in entries) w.Write(entry);
        }
    }

    public static void Preview(int size, string path) {
        using (Bitmap bmp = Render(size)) {
            bmp.Save(path, ImageFormat.Png);
        }
    }
}
"@

Add-Type -TypeDefinition $source -ReferencedAssemblies System.Drawing

[IcoBuilder]::Write([int[]]@(16, 24, 32, 48, 64, 128, 256), "$outDir\rlx.ico")

Get-Item "$outDir\rlx.ico" | Select-Object FullName, Length


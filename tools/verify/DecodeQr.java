import com.google.zxing.BinaryBitmap;
import com.google.zxing.DecodeHintType;
import com.google.zxing.LuminanceSource;
import com.google.zxing.MultiFormatReader;
import com.google.zxing.Result;
import com.google.zxing.common.HybridBinarizer;

import javax.imageio.ImageIO;
import java.awt.image.BufferedImage;
import java.io.File;
import java.util.ArrayList;
import java.util.List;
import java.util.Map;

/**
 * Decodes a QR code from a PNG using only the ZXing core jar (no javase
 * artifact needed). Usage: DecodeQr &lt;png&gt; [cropX cropY cropW cropH ...]
 * Prints "QR_DECODE_OK format=... text=<payload>" or "QR_DECODE_FAIL".
 */
public class DecodeQr {
    static class ImageLuminance extends LuminanceSource {
        private final byte[] lum;

        ImageLuminance(BufferedImage img, int x, int y, int w, int h) {
            super(w, h);
            lum = new byte[w * h];
            int[] px = img.getRGB(x, y, w, h, null, 0, w);
            for (int i = 0; i < px.length; i++) {
                int p = px[i];
                int r = (p >> 16) & 0xff, g = (p >> 8) & 0xff, b = p & 0xff;
                lum[i] = (byte) ((r * 306 + g * 601 + b * 117) >> 10);
            }
        }

        @Override
        public byte[] getRow(int y, byte[] row) {
            if (row == null || row.length < getWidth()) row = new byte[getWidth()];
            System.arraycopy(lum, y * getWidth(), row, 0, getWidth());
            return row;
        }

        @Override
        public byte[] getMatrix() {
            return lum;
        }
    }

    public static void main(String[] args) throws Exception {
        if (args.length < 1) {
            System.out.println("usage: DecodeQr <png> [cropX cropY cropW cropH ...]");
            System.exit(2);
        }
        BufferedImage img = ImageIO.read(new File(args[0]));
        if (img == null) {
            System.out.println("QR_DECODE_FAIL cannot read image");
            System.exit(2);
        }
        List<int[]> regions = new ArrayList<>();
        for (int i = 1; i + 3 < args.length; i += 4) {
            int x = Math.max(0, Integer.parseInt(args[i]));
            int y = Math.max(0, Integer.parseInt(args[i + 1]));
            int w = Math.min(Integer.parseInt(args[i + 2]), img.getWidth() - x);
            int h = Math.min(Integer.parseInt(args[i + 3]), img.getHeight() - y);
            if (w > 0 && h > 0) regions.add(new int[]{x, y, w, h});
        }
        regions.add(new int[]{0, 0, img.getWidth(), img.getHeight()});
        for (int[] reg : regions) {
            try {
                LuminanceSource src = new ImageLuminance(img, reg[0], reg[1], reg[2], reg[3]);
                BinaryBitmap bmp = new BinaryBitmap(new HybridBinarizer(src));
                Result res = new MultiFormatReader().decode(bmp, Map.of(DecodeHintType.TRY_HARDER, Boolean.TRUE));
                System.out.println("QR_DECODE_OK format=" + res.getBarcodeFormat() + " text=" + res.getText());
                return;
            } catch (Exception e) {
                System.out.println("decode attempt failed (" + reg[2] + "x" + reg[3] + "): " + e.getClass().getSimpleName());
            }
        }
        System.out.println("QR_DECODE_FAIL");
        System.exit(2);
    }
}

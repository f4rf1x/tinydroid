//! Copy two NV12 planes to packed Y, U, V planes without copying row padding.
//! Coded dimensions and the display crop are deliberately separate.
#[derive(Clone, Copy)]
pub(crate) struct Layout {
    width: usize,
    height: usize,
    y_stride: usize,
    uv_stride: usize,
    y_size: usize,
    size: usize,
}

impl Layout {
    pub(crate) fn new(width: usize, height: usize, crop: [usize; 4],
        y_stride: usize, uv_stride: usize, y: &[u8], uv: &[u8]) -> Option<Self> {
        let [left, top, visible_width, visible_height] = crop;
        if width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0
            || visible_width == 0 || visible_height == 0
            || (left | top | visible_width | visible_height) % 2 != 0
            || left.checked_add(visible_width)? > width
            || top.checked_add(visible_height)? > height
            || y_stride < width || uv_stride < width { return None; }
        let needed = |rows: usize, stride: usize| (rows - 1).checked_mul(stride)?.checked_add(width);
        if y.len() < needed(height, y_stride)? || uv.len() < needed(height / 2, uv_stride)? {
            return None;
        }
        let y_size = width.checked_mul(height)?;
        let size = y_size.checked_add(y_size / 2)?;
        Some(Self { width, height, y_stride, uv_stride, y_size, size })
    }

    pub(crate) fn size(self) -> usize { self.size }

    // The caller supplies the same planes used to construct this layout.
    pub(crate) fn copy(self, y: &[u8], uv: &[u8], out: &mut [u8]) -> Option<()> {
        if out.len() != self.size { return None; }
        // Recheck lengths so an accidentally shorter slice cannot cause a panic.
        if y.len() < (self.height - 1).checked_mul(self.y_stride)?.checked_add(self.width)?
            || uv.len() < (self.height / 2 - 1).checked_mul(self.uv_stride)?.checked_add(self.width)? {
            return None;
        }
        let (luma, chroma) = out.split_at_mut(self.y_size);
        let (u, v) = chroma.split_at_mut(self.y_size / 4);
        for row in 0..self.height {
            let from = row * self.y_stride;
            let to = row * self.width;
            luma[to..to + self.width].copy_from_slice(&y[from..from + self.width]);
        }
        for row in 0..self.height / 2 {
            let from = row * self.uv_stride;
            let to = row * (self.width / 2);
            for (col, pair) in uv[from..from + self.width].chunks_exact(2).enumerate() {
                u[to + col] = pair[0];
                v[to + col] = pair[1];
            }
        }
        Some(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn nv12_padding_and_plane_order() {
        let y = [1, 2, 3, 4, 99, 99, 5, 6, 7, 8];
        let uv = [10, 20, 30, 40];
        let l = Layout::new(4, 2, [0, 0, 4, 2], 6, 8, &y, &uv).unwrap();
        let mut out = vec![0; l.size()];
        l.copy(&y, &uv, &mut out).unwrap();
        assert_eq!(out, [1, 2, 3, 4, 5, 6, 7, 8, 10, 30, 20, 40]);
    }

    #[test]
    fn nv12_full_hd_coded_height_and_crop() {
        let (w, h, stride) = (1920, 1088, 2048);
        let mut y = vec![99; stride * h];
        let mut uv = vec![99; stride * h / 2];
        for row in 0..h { y[row * stride..row * stride + w].fill(if row < 1080 { 17 } else { 42 }); }
        for row in 0..h / 2 {
            for pair in uv[row * stride..row * stride + w].chunks_exact_mut(2) { pair.copy_from_slice(&[90, 170]); }
        }
        let l = Layout::new(w, h, [0, 0, 1920, 1080], stride, stride, &y, &uv).unwrap();
        let mut out = vec![0; l.size()];
        l.copy(&y, &uv, &mut out).unwrap();
        assert!(out[..w * 1080].iter().all(|&x| x == 17));
        assert!(out[w * 1080..w * h].iter().all(|&x| x == 42));
        assert!(out[w * h..w * h * 5 / 4].iter().all(|&x| x == 90));
        assert!(out[w * h * 5 / 4..].iter().all(|&x| x == 170));
    }

    #[test]
    fn nv12_reject_invalid_inputs() {
        let b = [0; 16];
        assert!(Layout::new(4, 4, [0, 0, 4, 4], 4, 4, &b[..15], &b).is_none());
        assert!(Layout::new(4, 4, [0, 0, 4, 4], 4, 4, &b, &b[..7]).is_none());
        assert!(Layout::new(4, 4, [0, 0, 6, 4], 4, 4, &b, &b).is_none());
        assert!(Layout::new(4, 4, [1, 0, 2, 4], 4, 4, &b, &b).is_none());
        assert!(Layout::new(4, 4, [0, 0, 4, 4], 3, 4, &b, &b).is_none());
        assert!(Layout::new(4, 4, [0, 0, 4, 4], usize::MAX, 4, &b, &b).is_none());
        assert!(Layout::new(0, 4, [0, 0, 0, 4], 4, 4, &b, &b).is_none());
        let l = Layout::new(4, 4, [0, 0, 4, 4], 4, 4, &b, &b).unwrap();
        assert!(l.copy(&b[..15], &b, &mut [0; 24]).is_none());
        assert!(l.copy(&b, &b, &mut [0; 23]).is_none());
    }
}

"""python test_score.py: the score's sums on pictures made by hand, without a graphics card."""
import json
import tempfile
import unittest
from pathlib import Path

import numpy as np

import score


def plate(shade=True):
    """A flat floor of 80 x 60: sunlit on the left; on the right open shade, then deep shade, a strip of contact shadow between."""
    r = score.Reference.__new__(score.Reference)
    size = (60, 80)
    r.about = {"scene": "plate", "camera": "top", "hash": "0", "paths": 1, "card_seconds": 0, "sky": [1, 1, 1], "sun": [np.pi] * 3}
    r.albedo, r.normal = np.full((*size, 3), 0.5), np.tile([0.0, 1.0, 0.0], (*size, 1))
    r.mesh, r.open, r.facing = np.ones(size), np.ones(size), np.ones(size)
    r.share, r.near = np.ones(size), np.zeros(size)
    if shade: r.share[:, 40:], r.open[:, 60:], r.near[:, 40:50] = 0, 0.1, 1
    r.other = np.zeros(size, bool)
    r.seen, r.variance = r.mesh > 0, np.zeros((*size, 3))
    sky, sun = r.albedo * r.open[..., None], r.albedo * r.share[..., None] * 4
    r.parts = {"sun_straight": sun, "sun_bounce": 0 * sun, "sky_straight": sky, "sky_bounce": 0 * sky}
    r.regions = {name: score.eroded(mask) for name, mask in r._regions().items()}
    r.smooth, r.picture = r._smooth_blocks(), r.compose(r.parts)
    return r


class Score(unittest.TestCase):
    def test_the_reference_itself_is_right(self):
        report, _ = score.score(plate().picture, plate())
        self.assertEqual((report["score"], report["complete"], report["failed_by_sun_error"]), (0, True, False))

    def test_shade_one_stop_too_bright(self):
        r = plate()
        drawn = score.Picture(r.picture.sun, np.where(r.share[..., None] > 0, 1, 2) * r.picture.sky)
        report, _ = score.score(drawn, r)
        self.assertAlmostEqual(report["open_shade_contrast"], -1, 1)
        self.assertAlmostEqual(report["contact_error"], 1, 1)
        self.assertEqual(report["sun_error"], 0)

    def test_a_region_with_few_pixels_is_null(self):
        r = plate(shade=False)
        report, _ = score.score(r.picture, r)
        self.assertIsNone(report["deep_shade_contrast"])
        self.assertFalse(report["complete"])

    def test_black_shade_stays_finite(self):
        r = plate()
        report, _ = score.score(score.Picture(r.picture.sun, 0 * r.picture.sky), r)
        self.assertTrue(np.isfinite(report["score"]))
        self.assertIsNone(report["shade_colour"])

    def test_blocks_across_an_edge_are_left_out(self):
        r = plate()
        r.mesh[:, 42:] = 2
        self.assertFalse(r._smooth_blocks()[:, 10].any())
        self.assertTrue(r._smooth_blocks()[:, 9].all())

    def test_layers_are_turned_the_right_way_up(self):
        with tempfile.TemporaryDirectory() as folder:
            path = Path(folder) / "a.bin"
            path.write_bytes(b"SE_LAYER 1 2 1 1 16\n" + np.array([1, 2], np.float16).tobytes())  # the bottom row first
            self.assertEqual(score.read_layer(path).ravel().tolist(), [2, 1])

    def test_the_report_is_written_and_read_back(self):
        r = plate()
        report, errors = score.score(r.picture, r)
        with tempfile.TemporaryDirectory() as folder:
            score.write(folder, report, errors, r)
            self.assertEqual(json.loads((Path(folder) / "score.json").read_text(encoding="utf-8")), report)
            self.assertEqual(len(list(Path(folder).glob("map_*.png"))), 3)

    def test_a_ceiling_on_the_light_breaks_the_sum(self):
        r = plate()
        sun, sky = r.picture.sun, r.picture.sky
        self.assertAlmostEqual(score.linearity(sun, sky, sun + sky, r), 0)
        self.assertGreater(score.linearity(sun, sky, np.minimum(sun + sky, 1), r), score.MOST_LEFT)

    def test_frames_that_tremble_are_told(self):
        r = plate()
        self.assertEqual(score.frame_noise(np.stack([r.picture.both] * 3), r), 0)
        self.assertAlmostEqual(score.frame_noise(np.stack([r.picture.both, 2 * r.picture.both]), r), 0.5)

    def test_another_surface_is_left_out(self):
        r = plate()
        r.about["from"] = [0, 10, 0]
        place = np.zeros((*r.mesh.shape, 3)) + [0.5, 0, 0]
        position, normal = np.concatenate([place, np.ones((*r.mesh.shape, 1))], -1), np.concatenate([r.normal, np.ones((*r.mesh.shape, 1))], -1)
        position[:, :10, 1], normal[:, 10:20, :3], position[:, 20:30] = 1, [1, 0, 0], 0
        other = r._other_surface(place, position, normal)
        self.assertTrue(other[:, :30].all())
        self.assertFalse(other[:, 30:].any())

    def test_pictures_have_to_say_what_drew_them(self):
        drawn = lambda **about: type("Drawn", (), {"about": {**dict.fromkeys(score.BUILT, "a"), **about}})()
        self.assertEqual(score.built_from(drawn(), drawn()), dict.fromkeys(score.BUILT, "a"))
        for wrong in ((drawn(engine_commit=None), drawn()), (drawn(), drawn(engine_commit="b"))):
            with self.assertRaises(SystemExit): score.built_from(*wrong)

    def test_the_map_is_red_for_too_much_light(self):
        r = plate()
        _, errors = score.score(score.Picture(r.picture.sun, np.where(r.share[..., None] > 0, 1, 4) * r.picture.sky), r)
        red, _, blue = np.asarray(score.error_map(errors["sum"], r))[30, 54]
        self.assertGreater(red, blue)


if __name__ == "__main__":
    unittest.main()

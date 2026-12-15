# SPDX-FileCopyrightText: 2026 Raphael Eismann
# SPDX-License-Identifier: GPL-3.0-or-later
"""Tests of the planning in fill_library_tags.py. Run: python3 -m unittest discover -s tools -p 'test_*.py'"""
import unittest

import fill_library_tags as fill


def empty_track(**over):
    track = {"title": "Some Artist - Some Title", "artist": "", "album": "", "year": 0,
             "audio": {"source": "Some Artist - Some Title.flac"}}
    track.update(over)
    return track


class Naming(unittest.TestCase):
    def test_normalise_ignores_case_punctuation_and_spacing(self):
        self.assertEqual(fill.normalise("Annē - Chicago  1980"), fill.normalise("annē-chicago 1980"))
        self.assertNotEqual(fill.normalise("A - B"), fill.normalise("A - C"))

    def test_the_artist_is_what_stands_before_the_first_dash(self):
        self.assertEqual(fill.artist_from_title("Annē - Chicago 1980"), "Annē")
        self.assertEqual(fill.artist_from_title("Aaron Hedges, Aerea Negrot - My Habit (Smash TV Remix)"),
                         "Aaron Hedges, Aerea Negrot")
        self.assertEqual(fill.artist_from_title("A - B - C"), "A")

    def test_no_artist_without_a_dash_or_with_an_empty_side(self):
        self.assertIsNone(fill.artist_from_title("Just A Title"))
        self.assertIsNone(fill.artist_from_title(" - Title"))
        self.assertIsNone(fill.artist_from_title("Artist-Title"))   # a hyphen inside a word is no separator
        self.assertIsNone(fill.artist_from_title("x" * 300 + " - Title"))

    def test_a_year_is_the_first_four_digits_in_range(self):
        self.assertEqual(fill.year_from_tag("2019-05-03"), 2019)
        self.assertEqual(fill.year_from_tag("2021"), 2021)
        self.assertIsNone(fill.year_from_tag("0000"))
        self.assertIsNone(fill.year_from_tag("n/a"))
        self.assertIsNone(fill.year_from_tag(""))


class Planning(unittest.TestCase):
    def plan(self, track, originals=(), tags=None):
        return fill.plan_for(track, find_originals=lambda name: list(originals), read_tags=lambda path: tags or {})

    def test_a_safe_original_gives_artist_album_and_year(self):
        plan = self.plan(empty_track(), ["/o/x.flac"], {"artist": "Real Artist", "album": "Real Album", "date": "2018-01-01"})
        self.assertEqual((plan.artist, plan.album, plan.year, plan.source), ("Real Artist", "Real Album", 2018, "original"))

    def test_the_original_wins_over_the_filename(self):
        plan = self.plan(empty_track(), ["/o/x.flac"], {"artist": "Tag Artist"})
        self.assertEqual(plan.artist, "Tag Artist")
        self.assertIsNone(plan.album)

    def test_an_original_without_an_artist_is_not_safe_so_the_filename_is_used(self):
        plan = self.plan(empty_track(), ["/o/x.flac"], {"album": "Only An Album"})
        self.assertEqual((plan.artist, plan.album, plan.source), ("Some Artist", None, "filename"))

    def test_two_originals_are_ambiguous_so_the_filename_is_used(self):
        plan = self.plan(empty_track(), ["/o/a.flac", "/o/b.flac"], {"artist": "Tag Artist"})
        self.assertEqual((plan.artist, plan.source), ("Some Artist", "filename"))

    def test_without_an_original_the_artist_comes_from_the_filename_only(self):
        plan = self.plan(empty_track())
        self.assertEqual((plan.artist, plan.album, plan.year, plan.source), ("Some Artist", None, None, "filename"))

    def test_nothing_to_plan_when_no_source_gives_an_artist(self):
        plan = self.plan(empty_track(title="No Dash Here"))
        self.assertTrue(plan.empty())

    def test_filled_fields_are_left_alone(self):
        plan = self.plan(empty_track(artist="Kept", year=2001), ["/o/x.flac"], {"artist": "Tag", "album": "Alb", "date": "2018"})
        self.assertIsNone(plan.artist)
        self.assertIsNone(plan.year)
        self.assertEqual(plan.album, "Alb")

    def test_the_arguments_for_a3t_fill(self):
        plan = fill.Plan(artist="A", album="B", year=2000, source="original")
        self.assertEqual(plan.fill_arguments(), ["--artist", "A", "--album", "B", "--year", "2000"])
        self.assertEqual(fill.Plan(artist="A", source="filename").fill_arguments(), ["--artist", "A"])


if __name__ == "__main__":
    unittest.main()

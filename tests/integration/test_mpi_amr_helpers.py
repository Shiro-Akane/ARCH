"""Independent domain and arithmetic checks for the native MPI evidence reader."""
import copy
import itertools
import unittest

import numpy as np

from test_mpi_amr import FIELDS, compare, totals, selected_cases


def uniform_state(dimension, roots, mixed=False):
    keys = [(0, *coordinates) for coordinates in itertools.product(*(range(n) for n in roots))]
    if mixed:
        keys.pop(0)
        keys.extend((1, *coordinates) for coordinates in itertools.product(
            *(range(2) if axis < dimension else range(1) for axis in range(3))))
    cells = 16 ** dimension
    fields = {name: np.full((len(keys), cells), 2.) for name in FIELDS}
    fields["X"] = np.broadcast_to(np.array([.25, .75])[None, :, None],
                                  (len(keys), 2, cells)).copy()
    fields["rhoX"] = 2. * fields["X"]
    return {"keys": keys, "dimension": dimension, "fields": fields,
            "clock": (0, 0., 0.), "repairs": np.zeros(4, dtype=np.uint64)}


class MpiAmrEvidence(unittest.TestCase):

    def test_full_case_matrix_is_preserved(self):
        cases = selected_cases("Sedov")
        self.assertEqual(len(cases), 54)
        self.assertEqual(len(set(cases)), 54)
        self.assertEqual(selected_cases("Sedov", smoke=True), [("RK2", "pcm", "periodic", 2)])
        self.assertEqual(selected_cases("Sedov", long_run=True), [("RK3", "muscl", "periodic", 4)])

    def test_named_subset_preserves_original_case_order(self):
        names = ["Sedov-RK3-ppm-reflecting-r4", "Sedov-Euler-pcm-outflow-r2"]
        self.assertEqual(selected_cases("Sedov", requested=names),
                         [("Euler", "pcm", "outflow", 2), ("RK3", "ppm", "reflecting", 4)])

    def test_invalid_or_duplicate_case_names_are_rejected(self):
        for names in (["Sod-RK2-pcm-periodic-r2"], ["Sedov-RK2-pcm-periodic-r2"] * 2):
            with self.assertRaises(ValueError):
                selected_cases("Sedov", requested=names)
        with self.assertRaises(ValueError):
            selected_cases("Sedov", smoke=True, requested=["Sedov-Euler-pcm-outflow-r2"])

    def test_unit_volume_and_species_in_all_dimensions(self):
        for dimension in (1, 2, 3):
            roots = tuple(2 if axis < dimension else 1 for axis in range(3))
            for mixed in (False, True):
                with self.subTest(dimension=dimension, mixed=mixed):
                    state = uniform_state(dimension, roots, mixed)
                    np.testing.assert_array_equal(totals(state, *roots), [2., 2., 2., 2., 2., .5, 1.5])

    def test_old_two_dimensional_default(self):
        value = uniform_state(2, (2, 2, 1), True)
        np.testing.assert_array_equal(totals(value, 2, 2), totals(value, 2, 2, 1))

    def test_out_of_domain_cannot_hide_behind_equal_volume(self):
        value = uniform_state(3, (2, 2, 2))
        value["keys"][0] = (0, 0, 0, 2)
        with self.assertRaisesRegex(AssertionError, "outside the domain"):
            totals(value, 2, 2, 2)

    def test_inactive_axis_must_remain_zero(self):
        value = uniform_state(2, (2, 2, 1))
        value["keys"][0] = (0, 0, 0, 1)
        with self.assertRaisesRegex(AssertionError, "outside the domain"):
            totals(value, 2, 2)

    def test_missing_octant_is_not_a_complete_domain(self):
        value = uniform_state(3, (2, 2, 2), True)
        value["keys"].pop()
        with self.assertRaisesRegex(AssertionError, "domain has a gap"):
            totals(value, 2, 2, 2)

    def test_invalid_levels_are_rejected(self):
        for level in (-1, 16):
            value = uniform_state(3, (2, 2, 2))
            value["keys"][0] = (level, 0, 0, 0)
            with self.assertRaisesRegex(AssertionError, "invalid leaf level"):
                totals(value, 2, 2, 2)

    def test_original_field_budget_is_retained(self):
        value = uniform_state(3, (2, 2, 2))
        candidate = copy.deepcopy(value)
        candidate["fields"]["rho"][0, 0] += 3.8e-13
        compare(value, candidate)
        candidate["fields"]["rho"][0, 0] = 2. + 4.2e-13
        with self.assertRaises(AssertionError):
            compare(value, candidate)

    def test_restart_preserves_signed_zero_bits(self):
        value = uniform_state(3, (2, 2, 2))
        value["fields"]["mom_w"][0, 0] = 0.
        candidate = copy.deepcopy(value)
        candidate["fields"]["mom_w"][0, 0] = -0.
        compare(value, candidate)
        with self.assertRaisesRegex(AssertionError, "native bits"):
            compare(value, candidate, exact=True)


if __name__ == "__main__":
    unittest.main()

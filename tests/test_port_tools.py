import unittest

from port.tools.addresses import layout
from port.tools.check_calls import differences


class AddressTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.variables, cls.ranges = layout()

    def test_main_program_keeps_its_addresses(self):
        found = {v.name: v for v in self.variables}
        self.assertEqual(0xFE5D4, found["lbl_800FE5D4"].address)
        self.assertEqual("src/static/static_8004C9FC.c", found["lbl_800FE5D4"].file)
        self.assertTrue(found["lbl_800FE5C8"].local)

    def test_modules_follow_in_their_original_order(self):
        found = {v.name: v.address for v in self.variables}
        start, end = self.ranges["game"]["bss"]
        self.assertEqual(0x170, found["lbl_3_bss_170"] - start)
        self.assertLessEqual(self.ranges["main"]["bss"][1], self.ranges["challenge"]["data"][0])
        self.assertLess(found["lbl_3_bss_170"], end)

    def test_no_overlaps(self):
        for variable in self.variables:
            self.assertLessEqual(variable.size, variable.room, variable.name)
        for module, kinds in self.ranges.items():
            if module != "main":  # its small variables have sections of their own
                self.assertLessEqual(kinds["data"][1], kinds["bss"][0], module)


class SharedNameTests(unittest.TestCase):
    def test_agreement(self):
        self.assertEqual([], differences({
            "a.c": "defines f void (i32)\ndefines x variable\n", "b.c": "uses f void (i32)\nuses x variable\n"}))

    def test_different_types(self):
        (message,) = differences({"a.c": "defines f void (i32)\n", "b.c": "uses f void ()\n"})
        self.assertIn("defined in a.c", message)
        self.assertIn("used in b.c", message)

    def test_variables(self):
        self.assertEqual(["undefined variable: x, used in a.c", "variable y is defined in a.c and b.c"], differences({
            "a.c": "uses x variable\ndefines y variable\n", "b.c": "defines y variable\n"}))


if __name__ == "__main__":
    unittest.main()

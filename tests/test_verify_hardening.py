import unittest

from verify_hardening import elf, macho, pe


class HardeningTests(unittest.TestCase):
    def test_elf_requires_full_relro_and_pie(self):
        report = """Type: DYN (Position-Independent Executable file)
  GNU_STACK  0x000000 0x000000 0x000000 0x00000 0x00000 RW  0x10
  GNU_RELRO  0x003000 0x004000 0x004000 0x00200 0x00200 R   0x1
  0x6ffffffb (FLAGS_1) Flags: NOW PIE"""
        self.assertTrue(all(elf(report).values()))
        self.assertTrue(all(elf(report.replace("RW  0x10", "RW  0")).values()))
        for token in ("GNU_RELRO", "NOW", "PIE", "RW"):
            with self.subTest(token=token):
                self.assertFalse(all(elf(report.replace(token, "RWE")).values()))

    def test_all_mach_slices(self):
        header = "MH_MAGIC_64 ARM64 ALL 0x00 EXECUTE 16 800 DYLDLINK PIE"
        self.assertTrue(all(macho(header).values()))
        for other in (header.replace("PIE", ""), header + " ALLOW_STACK_EXECUTION"):
            self.assertFalse(all(macho(header + "\n" + other).values()))

    def test_pe_needs_cfg_table(self):
        report = """    C160 DLL characteristics
                        Dynamic base
                        Guard
                    A Guard CF function count
             00017500 Guard Flags
                      CF Instrumented
                      FID table present"""
        self.assertTrue(all(pe(report).values()))
        for old, new in (("C160", "8160"), ("17500", "17100"), ("17500", "17400"), ("A Guard", "0 Guard")):
            with self.subTest(value=new):
                self.assertFalse(all(pe(report.replace(old, new)).values()))

    def test_unrecognized_output(self):
        for parse in (elf, macho, pe):
            self.assertFalse(all(parse("").values()))


if __name__ == "__main__":
    unittest.main()

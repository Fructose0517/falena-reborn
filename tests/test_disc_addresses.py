import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from tools import disc_addresses as da
from tools.discs import EU, US


class DiscAddressesTest(unittest.TestCase):
    def test_translation_uses_the_prepared_disc_and_refuses_missing_sites(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = root / "private/game/disc-manifest.json"
            manifest.parent.mkdir(parents=True)
            mapping = da.DiscAddresses(EU, root).path
            mapping.parent.mkdir(parents=True)
            mapping.write_text("us,eu,kind,evidence,note\n"
                               "0x1000,0x2000,code,unique window,synthetic\n"
                               "-0x10,-0x20,gp,identical masked body,synthetic\n")
            with patch.object(da, "ROOT", root):
                manifest.write_text(json.dumps(dict(serial=US.serial, boot=US.boot)))
                self.assertEqual(da.addr(0x1000), 0x1000)
                self.assertEqual(da.addr(0x2000), 0x2000)
                manifest.write_text(json.dumps(dict(serial=EU.serial, boot=EU.boot)))
                self.assertEqual(da.addr(0x1000), 0x2000)
                self.assertEqual(da.addr(-0x10), -0x20)
                with self.assertRaisesRegex(ValueError, "SLES-54087: no mapping for US address 0x2000"):
                    da.addr(0x2000)

    def test_map_rejects_duplicate_unaligned_and_unevidenced_entries(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            addresses = da.DiscAddresses(EU, root)
            addresses.path.parent.mkdir(parents=True)
            with self.assertRaisesRegex(ValueError, "Missing address map"):
                addresses.addr(0x1000)
            for rows in ("0x1000,0x2003,code,window,unaligned\n",
                         "0x1000,0x2000,code,,no evidence\n",
                         "0x1000,0x2000,code,window,one\n0x1000,0x2100,code,window,two\n"):
                addresses = da.DiscAddresses(EU, root)
                addresses.path.write_text("us,eu,kind,evidence,note\n" + rows)
                with self.assertRaisesRegex(ValueError, "invalid or duplicate"):
                    addresses.addr(0x1000)

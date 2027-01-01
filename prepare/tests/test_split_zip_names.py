"""Some ZIP writers use different path separators in the two name fields."""
import io
import unittest
import zipfile

import split_samples as g
from split_samples import program


def archive(data, separator=b'\\', method=zipfile.ZIP_DEFLATED):
    name = 'shaders/main.bin'
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, 'w', method) as z:
        z.writestr(name, data)
    return buf.getvalue().replace(name.encode(), name.encode().replace(b'/', separator), 1)


from split_samples import scan_zip


class ZipNames(unittest.TestCase):
    stages = g.nvn1('vs', 164), g.nvn1('ps', 165)
    body = program(stages)

    def test_separator(self):
        keys = [g.shader_program.skey(*s) for s in self.stages]
        for method in (zipfile.ZIP_DEFLATED, zipfile.ZIP_STORED):
            found, pairs, _, log = scan_zip(archive(self.body, method=method))
            self.assertEqual(list(found.items()), list(zip(keys, self.stages)))
            self.assertEqual(pairs, {tuple(keys)})
            self.assertEqual(log, '')

    def test_crc_and_distinct_name(self):
        data = bytearray(archive(self.body, method=zipfile.ZIP_STORED))
        data[data.index(self.body) + 19] ^= 1
        for bad in (data, archive(self.body, b'-')):
            found, pairs, extra, log = scan_zip(bad)
            self.assertFalse(found or pairs)
            self.assertEqual(extra[0], 'unreadable')
            self.assertEqual(log.count('[RED]'), 1, log)
            self.assertIn('shaders/main.bin', log)


if __name__ == '__main__':
    unittest.main()

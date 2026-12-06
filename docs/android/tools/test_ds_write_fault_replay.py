from ds_write_fault_replay import store_span, classify
import unittest


class TestStore(unittest.TestCase):
    def test_known_forms(self):
        regs = [0x1000 + i*0x100 for i in range(16)]
        rip = 0x9000
        cases = [
            ('8907',0x1700,4), ('488907',0x1700,8), ('668907',0x1700,2),
            ('8847f0',0x16f0,1), ('c7470401020304',0x1704,4),
            ('4889048f',0x1700+4*0x1100,8), ('4b89448d10',0x1d00+4*0x1900+16,8),
            ('890520000000',rip+6+32,4), ('66c705fcffffff1234',rip+9-4,2),
            ('89042500020000',0x200,4), ('648907',0x1700+0x5000,4),
            ('0f1107',0x1700,16), ('f30f1107',0x1700,4), ('f20f1107',0x1700,8),
            ('660fe707',0x1700,16), ('f30f7f07',0x1700,16),
            ('c5fde707',0x1700,32), ('c5f9e707',0x1700,16),
            ('c4c17de707',0x1f00,32), ('c5fe7f07',0x1700,32)]
        for code,start,width in cases:
            with self.subTest(code=code):
                self.assertEqual(store_span(bytes.fromhex(code),rip,regs,0x5000),(start,start+width))
        for code in ['', '89', '89c7', '8b07', 'f3aa', 'c5f96f07', 'c5e5e707', 'c5fce707', 'c5fae707', '62f17c487f07', '678907', 'f08907', 'c64f0001', '488905000000']:
            self.assertIsNone(store_span(bytes.fromhex(code),rip,regs),code)
        regs[7] = (1<<39)-2
        self.assertIsNone(store_span(bytes.fromhex('8907'),rip,regs))

    def test_dirty_spans(self):
        regs=[0]*16;regs[7]=0x1700
        pre=f'fault=0x1700 guest_rip=0x9000 fs=0x0 code_bytes=2 code=8907 gpr={",".join(format(x,"x") for x in regs)} '
        cases=[('spans=1 truncated=false dirty_bytes=4 ranges=1700+4@3','COVERED'),
               ('spans=1 truncated=false dirty_bytes=8 ranges=1700+8@3','PARTIAL: 4'),
               ('spans=1 truncated=false dirty_bytes=8 ranges=1708+8@3','DISJOINT'),
               ('spans=2 truncated=false dirty_bytes=8 ranges=1700+4@3,1700+4@4','INCOMPLETE'),
               ('spans=1 truncated=true dirty_bytes=4 ranges=1700+4@3','INCOMPLETE'),
               ('spans=2 truncated=false dirty_bytes=4 ranges=1700+4@3','INCOMPLETE')]
        for suffix,want in cases:
            self.assertTrue(classify(pre+suffix).startswith(want),(suffix,classify(pre+suffix)))
        self.assertTrue(classify('old report').startswith('INCOMPLETE'))

if __name__=='__main__': unittest.main()

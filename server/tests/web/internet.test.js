import assert from 'node:assert/strict'
import { test } from 'node:test'
import { connectionAddress } from '../../src_assets/common/assets/web/internet-address.js'

for (const [host, port, expected] of [
  [' 192.168.100.10 ', 49000, '192.168.100.10:49000'],
  ['my-pc.example.net', 47000, 'my-pc.example.net:47000'],
  ['mybeam.keenetic.link', 49000, 'mybeam.keenetic.link:49000'],
  ['home.keenetic.pro', 47000, 'home.keenetic.pro:47000'],
  ['HOME.keenetic.name', 49000, 'HOME.keenetic.name:49000'],
  ['100.90.80.70', 49000, '100.90.80.70:49000'],
  ['2001:db8::1', 49000, '[2001:db8::1]:49000'],
  ['[2001:db8::1]', 47000, '[2001:db8::1]:47000'],
  ['', 49000, ''], ['256.1.1.1', 49000, ''], ['127.1', 49000, ''],
  ['010.1.1.1', 49000, ''], ['192.168.1.1:49000', 49000, ''],
  ['pc.example.net:49000', 49000, ''], ['2001:broken::1', 49000, ''],
  ['https://pc.example.net', 49000, ''], ['user@pc.example.net', 49000, ''],
  ['pc.example.net/path', 49000, ''], ['bad..example.net', 49000, ''],
  ['-bad.example.net', 49000, ''], ['pc.example.net', 65536, ''],
  ['pc.example.net', 0, ''], ['pc.example.net', '49000', ''],
]) test(`Connection address ${host} / ${port}`, () => assert.equal(connectionAddress(host, port), expected))

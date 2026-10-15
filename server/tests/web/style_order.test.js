import {test} from 'node:test'
import assert from 'node:assert/strict'
import {orderBeamStyles} from '../../web-style-order.js'

test('bundled Bootstrap precedes shared theme and page-specific rules',()=>{
  const html='<html><head><link href="./assets/css/sunshine-base.css" rel="stylesheet"><link href="./assets/css/beam.css" rel="stylesheet"><style>.screen-map{height:260px}</style><script src="app.js"></script><link href="bundle.css" rel="stylesheet"></head><body>Beam</body></html>'
  const result=orderBeamStyles(html)
  assert.ok(result.indexOf('bundle.css')<result.indexOf('sunshine-base.css'))
  assert.ok(result.indexOf('sunshine-base.css')<result.indexOf('beam.css'))
  assert.ok(result.indexOf('beam.css')<result.indexOf('<style>'))
  assert.ok(result.includes('<script src="app.js"></script>'))
  assert.ok(result.includes('<body>Beam</body>'))
  assert.equal(orderBeamStyles(result),result,'ordering is idempotent')
})
test('standalone pages retain their inline styles and documents without a head are unchanged',()=>{
  assert.equal(orderBeamStyles('<body>Beam</body>'),'<body>Beam</body>')
  const result=orderBeamStyles('<head><style nonce="test">body{color:red}</style></head><body><style>.x{}</style></body>')
  assert.ok(result.includes('<style nonce="test">body{color:red}</style>'))
  assert.ok(result.endsWith('<body><style>.x{}</style></body>'))
})

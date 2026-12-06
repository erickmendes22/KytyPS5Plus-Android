#!/usr/bin/env node
// apksigner must exit successfully before its report is passed here.
function verifySignerReport(report,expected){
  if(!/^[0-9a-f]{64}$/i.test(expected))throw Error("Invalid pinned certificate");
  const signers=new Map();
  for(const line of report.split(/\r?\n/)){
    if(!/certificate SHA-256 digest:/i.test(line))continue;
    const m=line.match(/^\s*(?:(V[1-4](?:\.[0-9]+)?)\s+)?Signer(?:\s+#([1-9][0-9]*))?\s*:\s*certificate SHA-256 digest:\s*([a-f0-9]{64})\s*$/i)||
            line.match(/^\s*Signer\s+#([1-9][0-9]*)\s+certificate SHA-256 digest:\s*([a-f0-9]{64})\s*$/i);
    if(!m)throw Error("Unrecognized signing certificate digest format");
    const modern=m.length===4;
    const scheme=modern?(m[1]||"generic").toUpperCase():"generic";
    const index=modern?(m[2]||"1"):m[1];
    const digest=(modern?m[3]:m[2]).toLowerCase();
    if(index!=="1"||digest!==expected.toLowerCase()||signers.has(scheme))throw Error("APK signer count or certificate mismatch");
    signers.set(scheme,digest);
  }
  if(signers.size===0)throw Error("No verified APK signing certificate found");
  return [...signers.keys()].join(", ");
}
const fs=require("node:fs");
if(process.argv[2]==="--self-test"){
  const cases=[
  [
    "V2 from #1002",
    "V2 Signer: certificate DN: CN=KytyPS5 Plus Release, O=KytyPS5 Plus\nV2 Signer: certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d\nV2 Signer: certificate SHA-1 digest: f292fa92679c7e86ad9297b7ca3cec7c617800a0",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    true
  ],
  [
    "legacy",
    "Signer #1 certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    true
  ],
  [
    "V3",
    "V3 Signer: certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    true
  ],
  [
    "V3.1 numbered",
    "V3.1 Signer #1: certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    true
  ],
  [
    "multiple compatible schemes",
    "V1 Signer: certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d\nV2 Signer: certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    true
  ],
  [
    "wrong cert",
    "V2 Signer: certificate SHA-256 digest: 8f5f176fc9fc9654de485ac73a8d1873ceb2b61122fd93f9da95717aa1309ee0",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    false
  ],
  [
    "second signer",
    "Signer #1 certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d\nSigner #2 certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    false
  ],
  [
    "different scheme cert",
    "V2 Signer: certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d\nV3 Signer: certificate SHA-256 digest: 8f5f176fc9fc9654de485ac73a8d1873ceb2b61122fd93f9da95717aa1309ee0",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    false
  ],
  [
    "duplicate same scheme",
    "V2 Signer: certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d\nV2 Signer: certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    false
  ],
  [
    "no digest",
    "Verified using v2 scheme: true",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    false
  ],
  [
    "bad digest",
    "V2 Signer: certificate SHA-256 digest: 580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    false
  ],
  [
    "unrecognized",
    "Unexpected certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    "6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    false
  ],
  [
    "wrong pin",
    "V2 Signer: certificate SHA-256 digest: 6580d74a358341ca3bc739fd1c6eb6524b702324f24ad35293e01ecc6c24417d",
    "garbage",
    false
  ]
];
  for(const [name,report,expected,want] of cases){
    let ok=true;
    try{verifySignerReport(report,expected)}catch(e){ok=false}
    if(ok!==want)throw Error("Signer regression: "+name);
  }
  console.log("APK signer report tests passed:",cases.length);
}else{
  try{console.log("Verified pinned APK certificate ("+verifySignerReport(fs.readFileSync(0,"utf8"),process.argv[2]||"")+")");}
  catch(e){console.error(e.message);process.exitCode=1;}
}

// 研究记录：从 zstd 压缩的会话 JSONL 中提取包含 ask_user_question 的行。
// 仅用于追溯本次需求确认过程，不属于产品代码，不随固件或 PC 工具分发。
// 归档副本把原调研脚本中的本机会话路径改为命令行参数；不要把个人会话文件复制进项目。
// 用法：node read_session.cjs <session.v4.jsonl.zstd>
const fs = require('node:fs');
const zlib = require('node:zlib');

const inputPath = process.argv[2];
if (!inputPath) {
  console.error('用法: node read_session.cjs <session.v4.jsonl.zstd>');
  process.exit(2);
}
const bytes = fs.readFileSync(inputPath);
console.log('size', bytes.length, 'first', bytes.subarray(0, 48).toString('hex'));

const frameStarts = [];
for (let i = 0; i < bytes.length - 3; i++) {
  if (bytes[i] === 0x28 && bytes[i + 1] === 0xb5 && bytes[i + 2] === 0x2f && bytes[i + 3] === 0xfd) {
    frameStarts.push(i);
  }
}
console.log('magic count', frameStarts.length, 'first idx', frameStarts.slice(0, 10));

const chunks = [];
for (let k = 0; k < frameStarts.length; k++) {
  const end = k + 1 < frameStarts.length ? frameStarts[k + 1] : bytes.length;
  try {
    chunks.push(zlib.zstdDecompressSync(bytes.subarray(frameStarts[k], end)));
  } catch (err) {
    console.log('err frame', k, err.message);
  }
}
const text = Buffer.concat(chunks).toString('utf8');
console.log('decoded', text.length);

for (const line of text.split(/\r?\n/)) {
  if (!line.includes('ask_user_question')) continue;
  console.log(line.slice(0, 26000) + '\n---');
}

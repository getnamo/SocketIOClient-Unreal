// Socket.IO application payload for a dedicated binary batch event.
// Returned buffers are views. Copy a record if you need independent storage.
function decodeBinaryBatch(bytes) {
    if (!Buffer.isBuffer(bytes) || bytes.length < 8 || bytes.length > 1000000 ||
        bytes.readUInt32BE(0) !== 0x53494231) return null; // SIB1
    const count = bytes.readUInt32LE(4);
    if (!count || count > 1024) return null;
    const records = [];
    let offset = 8;
    for (let i = 0; i < count; ++i) {
        if (bytes.length - offset < 4) return null;
        const length = bytes.readUInt32LE(offset);
        offset += 4;
        if (length > bytes.length - offset) return null;
        records.push(bytes.subarray(offset, offset + length));
        offset += length;
    }
    return offset === bytes.length ? records : null;
}

function encodeBinaryBatch(records) {
    if (!Array.isArray(records) || !records.length || records.length > 1024) return null;
    let total = 8 + 4 * records.length;
    for (const record of records) {
        if (!Buffer.isBuffer(record) || record.length > 1000000 - total) return null;
        total += record.length;
    }
    const bytes = Buffer.alloc(total);
    bytes.write('SIB1');
    bytes.writeUInt32LE(records.length, 4);
    let offset = 8;
    for (const record of records) {
        bytes.writeUInt32LE(record.length, offset);
        offset += 4;
        record.copy(bytes, offset);
        offset += record.length;
    }
    return bytes;
}

module.exports = { encodeBinaryBatch, decodeBinaryBatch };

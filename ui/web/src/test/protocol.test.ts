import { readFileSync } from 'node:fs';
import { resolve } from 'node:path';
import { describe, expect, it } from 'vitest';
import {
  getUtf8ByteLength,
  INCOMING_MESSAGE_TYPES,
  normalizeSourceLanguage,
  OUTGOING_MESSAGE_TYPES,
  parseIncomingMessage,
  PROTOCOL_VERSION,
} from '../bridge/protocol';

describe('protocol_v1 validation & contract parity', () => {
  it('matches contracts/protocol_v1.json enum exactly', () => {
    const contractPath = resolve(__dirname, '../../../../contracts/protocol_v1.json');
    const schema = JSON.parse(readFileSync(contractPath, 'utf8')) as {
      properties: { type: { enum: string[] } };
    };
    const contractSet = new Set(schema.properties.type.enum);
    const tsSet = new Set<string>([...OUTGOING_MESSAGE_TYPES, ...INCOMING_MESSAGE_TYPES]);
    expect(tsSet).toEqual(contractSet);
  });

  it('accepts valid incoming message with protocolVersion 1', () => {
    const parsed = parseIncomingMessage({
      protocolVersion: PROTOCOL_VERSION,
      uiGeneration: 3,
      requestId: 'ui-001',
      type: 'translation.failed',
      revision: 12,
      payload: { requestId: 'main-1', code: 'timeout', message: 'Timed out', retryable: true },
    });
    expect(parsed).not.toBeNull();
    expect(parsed?.type).toBe('translation.failed');
    expect(parsed?.uiGeneration).toBe(3);
    expect(parsed?.revision).toBe(12);
  });

  it('rejects wrong protocolVersion or unknown message type', () => {
    expect(
      parseIncomingMessage({
        protocolVersion: 2,
        uiGeneration: 1,
        type: 'state.snapshot',
        payload: {},
      }),
    ).toBeNull();

    expect(
      parseIncomingMessage({
        protocolVersion: 1,
        uiGeneration: 1,
        type: 'evil.exec',
        payload: {},
      }),
    ).toBeNull();
  });

  it('normalizes legacy auto source language and measures UTF-8 byte length', () => {
    expect(normalizeSourceLanguage('auto')).toBe('自动检测');
    expect(normalizeSourceLanguage('')).toBe('自动检测');
    expect(normalizeSourceLanguage('英语')).toBe('英语');
    expect(getUtf8ByteLength('你好')).toBe(6);
    expect(getUtf8ByteLength('hello')).toBe(5);
  });
});

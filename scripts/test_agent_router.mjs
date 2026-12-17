#!/usr/bin/env node
// Run this script directly for an offline AppKit + stdio MCP integration test.
// The probe-only SONORA_TEST_CLI makes this same file stand in for either CLI.
import { spawn, spawnSync } from 'node:child_process';
import { createInterface } from 'node:readline';
import { fileURLToPath } from 'node:url';
import assert from 'node:assert/strict';

const args = process.argv.slice(2);
if (!process.env.SONORA_TEST_CLI) {
    for (const route of [[], ['--claude']]) {
        for (const mode of ['--agent-audio', '--decline', '--stop', '--switch', '--resume-check',
            '--auto-edits', '--auto-all', '--change-mode', '--agent-audio --auto-edits', '--agent-audio --auto-all',
            '--picker --resume-check']) {
            const { status, stderr } = spawnSync(args[0] || 'build-release/tools/control_probe',
                ['--agent-turn', ...route, ...mode.split(' ')], { timeout: 15000, encoding: 'utf8',
                    env: { ...process.env, SONORA_TEST_PICKER: mode.includes('--picker') ? '1' : '', SONORA_TEST_CLI: fileURLToPath(import.meta.url) } });
            assert.equal(status, 0, stderr);
            console.log('PASS', route.length ? 'Claude Code' : 'Codex', mode);
        }
    }
} else {
    if (args[0] === 'app-server' || args.includes('--input-format')) {
        const input = createInterface({ input: process.stdin })[Symbol.asyncIterator]();
        const next = async () => JSON.parse((await input.next()).value);
        const first = await next();
        if (args[0] === 'app-server') {
            assert.equal(first.method, 'initialize');
            console.log(JSON.stringify({ id: first.id, result: {} }));
            assert.equal((await next()).method, 'initialized');
            const request = await next();
            assert.equal(request.method, 'model/list');
            console.log(JSON.stringify({ id: request.id, result: { data: [
                { model: 'hidden', hidden: true }, { model: '--bad' }, { model: 'test-codex', displayName: 'Test model' }] } }));
        } else {
            assert.equal(first.request.subtype, 'initialize');
            console.log(JSON.stringify({ type: 'control_response', response: { request_id: first.request_id,
                response: { models: [{ value: 'default' }, { value: 'test-claude', displayName: 'Test model' }] } } }));
        }
        await next(); // Router owns this discovery process. It must never send a prompt.
        assert.fail('Unexpected discovery message');
    }
    const codex = args[0] === 'exec';
    const option = name => args[args.indexOf(name) + 1];
    if (process.env.SONORA_TEST_PICKER) assert.equal(option('--model'), codex ? 'test-codex' : 'test-claude');
    else assert(!args.includes('--model'));
    const setting = key => JSON.parse(args.find(a => a.startsWith(key + '=')).slice(key.length + 1));
    if (codex) {
        assert(args.includes('--ignore-user-config'));
        assert.equal(option('--sandbox'), 'read-only');
    } else {
        assert(args.includes('--strict-mcp-config'));
        assert.equal(option('--tools'), '');
    }
    let prompt = '';
    for await (const chunk of process.stdin) prompt += chunk;
    const id = 'abcde000-f000-0000-0000-000000000001';
    const resume = prompt.includes('What tempo did you just set');
    if (resume) assert.equal(option(codex ? 'resume' : '--resume'), id);
    const emit = event => console.log(JSON.stringify(event));
    emit(codex ? { type: 'thread.started', thread_id: id } : { type: 'system', session_id: id });
    const mcp = codex ? { command: setting('mcp_servers.sonora.command'), args: setting('mcp_servers.sonora.args') }
        : JSON.parse(option('--mcp-config')).mcpServers.sonora;
    const server = spawn(mcp.command, mcp.args);
    const lines = createInterface({ input: server.stdout })[Symbol.asyncIterator]();
    let serial = 0;
    async function request(method, params = {}) {
        server.stdin.write(JSON.stringify({ jsonrpc: '2.0', method, id: ++serial, params }) + '\n');
        const response = JSON.parse((await lines.next()).value);
        assert.equal(response.id, serial);
        return response.result;
    }
    await request('initialize', { protocolVersion: '2025-06-18' });
    const tools = (await request('tools/list')).tools;
    const hasAudio = tools.some(tool => tool.name === 'sonora_attachment_listen');
    assert.equal(tools.length, hasAudio ? 35 : 34);
    if (hasAudio) {
        assert(!prompt.includes('UklGR'));
        const address = JSON.parse(prompt.match(/mode clip (\{[^}]+\})/)[1]);
        for (const [name, args] of [['sonora_attachment_listen', {}], ['sonora_clip_listen', address]]) {
            const result = await request('tools/call', { name, arguments: args });
            const data = JSON.parse(result.content[0].text).data;
            const raw = name.includes('attachment');
            assert(Math.abs(data.peakDbFS - (raw ? -6.02 : -12.04)) < .1);
            assert(Math.abs(data.timeline[0].peakHz - (raw ? 880 : 440)) < 2);
            assert(Math.abs(data.timeline.at(-1).peakHz - (raw ? 220 : 440)) < 2);
            assert.equal(data.wav, undefined);
            assert.equal(result.content[1].mimeType, 'image/png');
            const wav = Buffer.from(result.content[2].data, 'base64');
            assert.equal(wav.subarray(0, 4).toString(), 'RIFF');
            assert.equal(wav.readUInt32LE(wav.indexOf('data') + 4), 4 * 44100 * (raw ? 3 : 1));
        }
        const extra = await request('tools/call', { name: 'sonora_attachment_listen', arguments: { offsetSeconds: 2 } });
        assert(Math.abs(JSON.parse(extra.content[0].text).data.timeline[0].peakHz - 220) < 2);
        emit(codex ? { type: 'item.completed', item: { type: 'agent_message', text: '880 440 220 / 440' } }
            : { type: 'result', result: '880 440 220 / 440', session_id: id });
        server.stdin.end();
    } else {
        const inspect = await request('tools/call', { name: 'sonora_project_inspect' });
        const { revision } = JSON.parse(inspect.content[0].text);
        if (!resume) {
            const result = await request('tools/call', { name: 'sonora_edits_apply', arguments: {
                expectedRevision: revision, commands: [{ type: 'tempo.set', bpm: 137 }] } });
            assert(!result.isError);
        }
        emit(codex ? { type: 'item.completed', item: { type: 'agent_message', text: '137' } }
            : { type: 'result', result: '137', session_id: id });
        server.stdin.end();
    }
}

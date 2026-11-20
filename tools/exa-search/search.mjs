#!/usr/bin/env node
//
// search.mjs - Exa web search for QPulse research notes.
//
// Wraps Exa's search endpoint (official exa-js SDK) with highlights enabled, so
// the results carry the passages relevant to the query instead of whole pages.
// Handy when checking a QNX 8.0 signature or an RT-scheduling claim before it
// goes into docs/engineer3.md or verification_gaps.md.
//
// Usage:
//   node tools/exa-search/search.mjs "QNX 8.0 MsgSendPulse fixed priority"
//   node tools/exa-search/search.mjs -n 10 "priority inheritance pthread mutex QNX"
//
// EXA_API_KEY must be set in the environment (see .env.example). Get a key at
// https://dashboard.exa.ai/api-keys

import { pathToFileURL } from "node:url";
import Exa from "exa-js";

export const DEFAULT_QUERY =
  "QNX 8.0 pulse MsgSendPulse channel fixed priority real-time scheduling";

const DEFAULT_NUM_RESULTS = 5;

/**
 * Search the web through Exa and return ranked pages with highlights.
 *
 * @param {string} query natural-language query
 * @param {{ numResults?: number }} [options]
 * @returns {Promise<Array<{ title?: string, url: string, highlights?: string[] }>>}
 */
export async function searchWeb(query, { numResults = DEFAULT_NUM_RESULTS } = {}) {
  const apiKey = process.env.EXA_API_KEY;
  if (!apiKey) {
    throw new Error(
      "EXA_API_KEY is not set. Copy .env.example to .env and fill in your key, " +
        "then export it (PowerShell: $env:EXA_API_KEY) or run with " +
        "`node --env-file=.env tools/exa-search/search.mjs ...`.",
    );
  }

  const exa = new Exa(apiKey);
  const { results } = await exa.search(query, {
    type: "auto",
    numResults,
    contents: { highlights: true },
  });
  return results;
}

function usage() {
  console.log(
    [
      "Usage: node tools/exa-search/search.mjs [-n <count>] <query>",
      "",
      "  -n <count>   number of results (default " + DEFAULT_NUM_RESULTS + ")",
      "  -h, --help   show this help",
      "",
      "Requires EXA_API_KEY in the environment.",
    ].join("\n"),
  );
}

async function main(argv) {
  let numResults = DEFAULT_NUM_RESULTS;
  const words = [];

  for (let i = 0; i < argv.length; i++) {
    const arg = argv[i];
    if (arg === "-h" || arg === "--help") {
      usage();
      return 0;
    }
    if (arg === "-n" || arg === "--num-results") {
      const parsed = Number.parseInt(argv[++i], 10);
      if (!Number.isInteger(parsed) || parsed < 1) {
        console.error("error: -n needs a positive integer");
        return 2;
      }
      numResults = parsed;
      continue;
    }
    words.push(arg);
  }

  const query = words.join(" ").trim() || DEFAULT_QUERY;

  try {
    const results = await searchWeb(query, { numResults });
    for (const result of results) {
      console.log(`\n${result.title || "(untitled)"}\n  ${result.url}`);
      for (const highlight of result.highlights || []) {
        console.log(`  - ${highlight.replace(/\s+/g, " ").trim()}`);
      }
    }
    console.log(`\n${results.length} result(s) for: ${query}`);
    return 0;
  } catch (err) {
    console.error(`Exa search failed: ${err instanceof Error ? err.message : err}`);
    return 1;
  }
}

const invokedDirectly =
  process.argv[1] && import.meta.url === pathToFileURL(process.argv[1]).href;

if (invokedDirectly) {
  process.exitCode = await main(process.argv.slice(2));
}
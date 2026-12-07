import type { Lang } from "./locales";

import ChatCodingWebm from "@/assets/features/chat-coding.webm?url";
import EventWebm from "@/assets/features/event.webm?url";
import LocalLuaWebm from "@/assets/features/locallua.webm?url";
import McpWebm from "@/assets/features/mcp.webm?url";
import MemoryWebm from "@/assets/features/memory.webm?url";
import MultiWebm from "@/assets/features/multi.webm?url";

import ChatCodingWebmEn from "@/assets/features/chat-coding-en.webm?url";
import EventWebmEn from "@/assets/features/event-en.webm?url";
import LocalLuaWebmEn from "@/assets/features/locallua-en.webm?url";
import McpWebmEn from "@/assets/features/mcp-en.webm?url";
import MemoryWebmEn from "@/assets/features/memory-en.webm?url";
import MultiWebmEn from "@/assets/features/multi-en.webm?url";

import VideoBV1kookBYEi7Thumbnail from "@/assets/video-thumbnail/bilibili-BV1kookBYEi7.webp?url";
import VideoS0czt7Ld5fwThumbnail from "@/assets/video-thumbnail/youtube-S0czt7Ld5fw.webp?url";
import VideoBV1UX9rBiEZ9TThumbnail from "@/assets/video-thumbnail/bilibili-BV1UX9rBiEZ9.webp?url";
import VideoBV1QiohBEEt5Thumbnail from "@/assets/video-thumbnail/bilibili-BV1QiohBEEt5.webp?url";
import VideoYoutubeCo8AjEXiu8AThumbnail from "@/assets/video-thumbnail/youtube-co8AjEXiu8A.webp?url";
import VideoYoutubeD5VSzg2dSYwThumbnail from "@/assets/video-thumbnail/youtube-d5VSzg2dSYw.webp?url";

export interface TerminalLine {
  cls: "prompt" | "output" | "info" | "warn";
  text: string;
}


export interface FeatAndDemoItem {
  title: string;
  desc: string;
  video: string;
  posterTime: number;
}

export interface HighlightItem {
  title: string;
  subtitle: string;
  detail: string;
}

export interface VideoCaseItem {
  thumbnail: string;
  title: string;
  videoUrl: string;
}

export interface HomeContent {
  metaTitle: string;
  metaDescription: string;
  terminalTitle: string;
  asciinemaLabel: string;
  heroBadge: string;
  heroDescription: string; // HTML string
  heroEspressifPrefix: string;
  flashOnline: string;
  getStartedDocs: string;
  ctaStripLine: string;
  ctaPillDoc: string;
  finalCtaHeading: string;
  getStarted: string;
  highlights: HighlightItem[];
  whatsMissingAfterIoTTitle: string;
  whatsMissingAfterIoTP1: string;
  whatsMissingAfterIoTP2: string;
  techAdvantagesTitle: string;
  featAndDemos: FeatAndDemoItem[];
  videoCasesTitle: string;
  videoCases: VideoCaseItem[];
}

const en: HomeContent = {
  metaTitle: "ESP-Claw — Chat-as-Coding Edge Agent Framework for IoT | by Espressif",
  metaDescription:
    "ESP-Claw, Espressif's \"Chat-as-Coding\" Edge Agent Framework for IoT.",
  terminalTitle: "ESP-Claw — interactive demo",
  asciinemaLabel: "Asciinema Player Demo",
  heroBadge: "Local · Chat Coding · Edge Agent",
  heroDescription: "<b>Chat Coding</b> Edge AI Agent Framework for <b>IoT</b>",
  heroEspressifPrefix: "by",
  flashOnline: "Flash Online",
  getStartedDocs: "Get Started Docs",
  ctaStripLine: "Try it today — no cloud required",
  ctaPillDoc: "Get Started Document",
  finalCtaHeading: "Launch Your Agent Now",
  getStarted: "Get Started",
  highlights: [
    {
      title: "Chat as Creation",
      subtitle: "LLM + Lua Hybrid Engine",
      detail: "Define device behavior through natural conversation. LLM handles dynamic decisions; confirmed scripts solidify into local Lua rules that execute deterministically—even offline.",
    },
    {
      title: "Millisecond Response",
      subtitle: "Event-Driven Architecture",
      detail: "Devices react to real-time events instead of polling. A local event bus drives Lua rules for sensors and triggers, guaranteeing deterministic millisecond-latency response on or offline.",
    },
    {
      title: "Plug and Play",
      subtitle: "MCP Unifies Everything",
      detail: "Devices self-declare capabilities via MCP, replacing per-device adapters. ESP-Claw acts as both MCP Server and Client—exposing hardware to agents while calling external services.",
    },
    {
      title: "Grows with You",
      subtitle: "On-Chip Private Memory",
      detail: "Structured long-term memory lives entirely on-chip. Preferences and routines auto-extracted from conversations and events never leave the device. Tag-based retrieval stays efficient within MCU constraints.",
    },
  ],
  whatsMissingAfterIoTTitle: "What's missing after IoT?",
  whatsMissingAfterIoTP1: "Traditional IoT stops at simple connectivity. Devices can connect but not think; execute but not decide. Heavy cloud reliance and rigid rules keep them purely passive.",
  whatsMissingAfterIoTP2: "ESP-Claw pushes the Agent Runtime directly to the edge, transforming ESP chips from passive \"execution nodes\" into active \"decision centers\" that perceive, reason, and act locally—breaking free from cloud dependency.",
  techAdvantagesTitle: "Technological Advantages of ESP-Claw",
  featAndDemos: [
    {
      title: "No Programming Required, \"Chat as Creation\"",
      desc: "Generate various driver codes through natural language descriptions. Just send requirements via IM.",
      video: ChatCodingWebmEn,
      posterTime: 10,
    },
    {
      title: "Complex Applications, Handled with Ease",
      desc: "Combine multiple peripherals freely, orchestrated by LLM, to realize complex applications.",
      video: MultiWebmEn,
      posterTime: 16,
    },
    {
      title: "Stable Operation for Critical Tasks",
      desc: "Critical operations can be saved as Lua scripts. Reproducible execution ensures stable operation.",
      video: LocalLuaWebmEn,
      posterTime: 8,
    },
    {
      title: "Event-Driven, Proactive Perception",
      desc: "Adopts an event-driven architecture, balancing local swiftness and LLM flexibility for cloud-edge collaboration.",
      video: EventWebmEn,
      posterTime: 16,
    },
    {
      title: "Standard Interfaces, Smart Expansion",
      desc: "Compatible with standard MCP protocol, supporting both Client and Server modes.",
      video: McpWebmEn,
      posterTime: 7,
    },
    {
      title: "Understands Your Needs, Adapts to You",
      desc: "Implements a localized structured long-term memory system. Intelligently records user preferences and habits, saved locally.",
      video: MemoryWebmEn,
      posterTime: 15,
    },
  ],
  videoCasesTitle: "How They Use ESP-Claw",
  videoCases: [
    {
      thumbnail: VideoBV1kookBYEi7Thumbnail,
      title: "Create Games Simply by Chatting",
      videoUrl: "https://www.youtube.com/watch?v=Nk3JbfvSVdw",
    },
    {
      thumbnail: VideoS0czt7Ld5fwThumbnail,
      title: "Running AI Agent on ESP32 S3 Board",
      videoUrl: "https://www.youtube.com/watch?v=S0czt7Ld5fw",
    },
    {
      thumbnail: VideoYoutubeCo8AjEXiu8AThumbnail,
      title: "How to Raise an ESP32 Claw",
      videoUrl: "https://www.youtube.com/watch?v=co8AjEXiu8A",
    },
    {
      thumbnail: VideoYoutubeD5VSzg2dSYwThumbnail,
      title: "ESP-Claw on M5Stack StickS3 & CoreS3",
      videoUrl: "https://www.youtube.com/watch?v=d5VSzg2dSYw",
    }
  ],
};

const table: Record<Lang, HomeContent> = {
  en,
};

export function getHomeContent(lang: Lang): HomeContent {
  return table[lang] ?? table.en;
}

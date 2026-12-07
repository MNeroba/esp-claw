import type { Lang } from "./locales";

export interface ChromeStrings {
  navHome: string;
  navDocs: string;
  navSkillsLab: string;
  navGitHub: string;
  navCta: string;
  footerTerms: string;
  footerPrivacy: string;
  footerTermsLink: string;
  footerPrivacyLink: string;
}

const en: ChromeStrings = {
  navHome: "Home",
  navDocs: "Documents",
  navSkillsLab: "Skills Lab",
  navGitHub: "GitHub",
  navCta: "Get Started",
  footerTerms: "Terms",
  footerTermsLink: "https://www.espressif.com/en/content/terms-use",
  footerPrivacy: "Privacy",
  footerPrivacyLink: "https://www.espressif.com/en/content/privacy",
};

const table: Record<Lang, ChromeStrings> = {
  en,
};

export function getChromeStrings(lang: Lang): ChromeStrings {
  return table[lang] ?? table.en;
}

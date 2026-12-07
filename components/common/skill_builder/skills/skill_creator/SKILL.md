---
{
  "name": "skill_creator",
  "description": "Prepare an administrator-reviewed draft of an on-device runtime Skill when the user explicitly asks to save a workflow; not for Apps or native firmware capabilities.",
  "metadata": {
    "cap_groups": [
      "cap_files",
      "cap_lua"
    ]
  }
}
---

# Skill Creator

Use this skill when the user explicitly asks to prepare a draft of an on-device runtime Skill. Draft creation is separate from administrator approval and publication.

Do not activate it for a generic request such as "add a feature" or "support X". Use `app_creator` for launcher-visible Apps. If the request needs a new C capability, driver, Kconfig option, firmware component, or build-time SYSTEM Skill, explain that firmware development is required.

This workflow prepares instruction-only runtime Skill drafts under the writable DATA root. It does not edit firmware source files or create native capabilities.

## Resolve The Draft Root

Before writing a draft, run:

```json
{"path":"{CUR_SKILL_DIR}/scripts/resolve_draft_root.lua","args":{}}
```

Treat the returned absolute path as `<DRAFT_ROOT>`. Do not assume `/fatfs`; DATA may be mounted on an SD card. If the path cannot be resolved, report the error and stop.

## Draft Contract

- Create exactly one file, `<DRAFT_ROOT>/<skill_id>/SKILL.md`.
- Keep the Skill instruction-only. Do not add scripts, references, or other files in this draft workflow.
- Use only operations already supported by the device's existing capabilities.
- Do not claim that a Skill adds firmware support that is not already compiled into the device.
- Never write drafts under the active `skills/` directory.
- Never call `publish_skill` or `remove_skill`. The Telegram administrator publishes a reviewed draft with `/skill approve <skill_id>`.

## Create A Draft

1. Read `{CUR_SKILL_DIR}/references/skill-package-spec.md` and confirm the requested behavior uses currently available capabilities.
2. Use a unique id containing only ASCII letters, digits, `_`, or `-`; do not overwrite an existing Skill.
3. Create `<DRAFT_ROOT>/<skill_id>/SKILL.md` with valid package frontmatter and concise instructions. Use no capability groups unless the Skill truly needs one.
4. Read the file back and verify the id, description, JSON frontmatter, and instructions.
5. Show the complete `SKILL.md` to the administrator and identify it as an unpublished draft. The administrator can inspect it again with `/skill show <skill_id>`.
6. Wait for the administrator to send `/skill approve <skill_id>`. Do not publish, activate, or remove anything as part of draft creation.

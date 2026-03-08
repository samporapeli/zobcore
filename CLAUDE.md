# Zobcore — Claude Code Guidelines

## Versioning

Bump the version of any component you modify before committing:

- **control-panel.html** — `CP_VERSION` constant near the top of the `<script>` block
- **server.js** — `version` field in `package.json`
- **docs/tekninen-kuvaus.html** has version info of each component

Use patch bumps (x.x.**N**) for fixes and small improvements, minor bumps (x.**N**.0) for new features.

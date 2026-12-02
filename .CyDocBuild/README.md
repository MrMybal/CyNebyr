# CyNebyr documentation sources

The generated manual is `../Documentation/Documentation.html`. Ship the complete
`Documentation/` directory. English and French sources use identical page IDs and
explicit anchors; update `revision` and `sourceRevision` together after translation.

Requires Node.js 22 or later. From this directory:

```sh
npm ci
npm run build
npm run check
```

Both commands regenerate the export. CyDoc is pinned to the included official
`vendor/cydoc-0.2.0.tgz` package, built from the CyDoc project. Do not install the
unrelated npm registry package named `cydoc` or edit generated reader files.
`notices.mjs` verifies the version and copies application and reader licenses.

Author human content under `manual/en` and `manual/fr`. Keep build records,
private notes and audit reports outside those roots, under ignored `internal/`
or the application's ignored `build/` directory. API identifiers and example
code stay literal in both languages. This text-only manual enables no media modules.

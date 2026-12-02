import { copyFile, mkdir, readFile, writeFile } from 'node:fs/promises';
import { fileURLToPath } from 'node:url';
import { dirname, join } from 'node:path';

const root = dirname(fileURLToPath(import.meta.url));
const output = join(root, '../Documentation/DocData');
const cydoc = JSON.parse(await readFile(join(root, 'node_modules/cydoc/package.json'), 'utf8'));
if (cydoc.version !== '0.2.0') throw new Error('CyNebyr requires CyDoc 0.2.0.');
await mkdir(join(output, 'licenses'), { recursive: true });
await copyFile(join(root, 'node_modules/cydoc/LICENSE'), join(output, 'licenses/CyDoc.LICENSE.txt'));
await copyFile(join(root, '../LICENSE'), join(output, 'licenses/CyNebyr.LICENSE.txt'));
for (const [name, license] of [['marked', 'LICENSE.md'], ['prismjs', 'LICENSE'], ['esbuild', 'LICENSE.md']]) {
  await copyFile(join(root, 'node_modules', name, license), join(output, 'licenses', `${name}.LICENSE.txt`));
}
await writeFile(join(output, 'toolchain.json'), JSON.stringify({ generator: 'CyDoc', version: cydoc.version }, null, 2) + '\n');

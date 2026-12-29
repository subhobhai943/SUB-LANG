'use strict';

const path = require('node:path');

function compileArgs(file, target, platform = process.platform) {
  const base = file.replace(/\.(sb|sub)$/i, '');
  if (target) {
    const suffix = target.endsWith('-windows') ? '.exe' : target === 'wasm32' ? '.wasm' : '';
    return [file, '--target', target, '-o', base + '_' + target + suffix];
  }
  const suffix = platform === 'win32' ? '.exe' : '';
  const output = base + suffix;
  return [file, '-o', output === file ? file + '.out' : output];
}

// Pass arguments directly to the tool. A running program may be reading stdin.
function createToolTask(vscode, name, binary, args, file, interactive) {
  const folder = file && vscode.workspace.getWorkspaceFolder(vscode.Uri.file(file));
  const cwd = folder ? folder.uri.fsPath : file ? path.dirname(file) : undefined;
  const task = new vscode.Task(
    { type: 'process', task: name, file }, folder || vscode.TaskScope.Workspace,
    name, 'SUB', new vscode.ProcessExecution(path.resolve(binary), args, { cwd })
  );
  task.presentationOptions = {
    reveal: vscode.TaskRevealKind.Always,
    panel: vscode.TaskPanelKind.Dedicated,
    focus: interactive,
    clear: true,
  };
  return task;
}

module.exports = { compileArgs, createToolTask };

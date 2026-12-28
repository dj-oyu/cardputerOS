/* Adapted from resolve 1.22.8, lib/sync.js and lib/node-modules-paths.js.
 * The SD filesystem has no symlinks. Builtins are resolved by the VM.
MIT License

Copyright (c) 2012 James Halliday

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
*/
import path from "node:path";
import {EXPORTS_PATTERN, packageExportsResolve, packageImportsResolve} from "./package-map.js";
const requireConditions = new Set(["node", "require"]);

var getNodeModulesDirs = function getNodeModulesDirs(absoluteStart, modules) {
    var prefix = '/';
    if ((/^([A-Za-z]:)/).test(absoluteStart)) {
        prefix = '';
    } else if ((/^\\\\/).test(absoluteStart)) {
        prefix = '\\\\';
    }

    var paths = [absoluteStart];
    var parsed = path.parse(absoluteStart);
    while (parsed.dir !== paths[paths.length - 1]) {
        paths.push(parsed.dir);
        parsed = path.parse(parsed.dir);
    }

    return paths.reduce(function (dirs, aPath) {
        return dirs.concat(modules.map(function (moduleDir) {
            return path.resolve(prefix, aPath, moduleDir);
        }));
    }, []);
};

export function resolveSync(x, parent, stat, readPackageSync, packageScope, isBuiltin,
                            conditions = requireConditions) {
    const basedir = path.dirname(parent);
    const seen = new Set();
    const extensions = ['.js', '.json', '.cjs'];
    const isFile = name => stat(name) === 1;
    const isDirectory = name => stat(name) === 2;
    // ensure that `basedir` is an absolute path at this point, resolving against the process' current working directory
    var absoluteStart = path.resolve(basedir);

    if ((/^(?:\.\.?(?:\/|$)|\/|([A-Za-z]:)?[/\\])/).test(x)) {
        var res = path.resolve(absoluteStart, x);
        if (x === '.' || x === '..' || x.slice(-1) === '/') res += '/';
        var m = loadAsFileSync(res) || loadAsDirectorySync(res);
        if (m) return m;
    } else {
        const scope = packageScope(parent);
        if (x.startsWith('#')) {
            const target = packageImportsResolve(x, parent, conditions, scope);
            if (target.startsWith('/')) return exact(target);
            if (isBuiltin(target)) return target;
            return resolveSync(target, scope.pjsonPath, stat, readPackageSync, packageScope, isBuiltin, conditions);
        }
        const match = EXPORTS_PATTERN.exec(x);
        if (match && scope?.name === match[1] && scope.exports != null)
            return mapped(scope, match);
        var n = loadNodeModulesSync(x, absoluteStart, match);
        if (n) return n;
    }

    var err = new Error("Cannot find module '" + x + "' from '" + parent + "'");
    err.code = 'MODULE_NOT_FOUND';
    throw err;

    function exact(target) {
        if (isFile(target)) return target;
        throw Object.assign(Error("Cannot find module '" + target + "'"), {code:'MODULE_NOT_FOUND'});
    }

    function mapped(pkg, match) {
        return exact(packageExportsResolve(pkg.pjsonPath, '.' + (match[2] || ''), pkg, parent, conditions));
    }

    function loadAsFileSync(x) {
        if (isFile(x)) {
            return x;
        }

        for (var i = 0; i < extensions.length; i++) {
            var file = x + extensions[i];
            if (isFile(file)) {
                return file;
            }
        }
    }

    function loadAsDirectorySync(x) {
        if (seen.has(x)) return;
        seen.add(x);
        var pkgfile = path.join(x, '/package.json');
        if (isFile(pkgfile)) {
            var pkg = readPackageSync(pkgfile);

            if (pkg && pkg.main) {
                if (typeof pkg.main !== 'string') {
                    var mainError = new TypeError('package “' + pkg.name + '” `main` must be a string');
                    mainError.code = 'INVALID_PACKAGE_MAIN';
                    throw mainError;
                }
                const main = pkg.main === '.' || pkg.main === './' ? 'index' : pkg.main;
                var m = loadAsFileSync(path.resolve(x, main));
                if (m) return m;
                var n = loadAsDirectorySync(path.resolve(x, main));
                if (n) return n;
            }
        }

        return loadAsFileSync(path.join(x, '/index'));
    }

    function loadNodeModulesSync(x, start, match) {
        var dirs = getNodeModulesDirs(start, ['node_modules']);

        for (var i = 0; i < dirs.length; i++) {
            if (match) {
                const pkg = readPackageSync(path.join(dirs[i], match[1], 'package.json'));
                if (pkg?.exports != null) return mapped(pkg, match);
            }
            var dir = path.join(dirs[i], x);
            if (isDirectory(path.dirname(dir))) {
                var m = loadAsFileSync(dir);
                if (m) return m;
                var n = loadAsDirectorySync(dir);
                if (n) return n;
            }
        }
    }
};

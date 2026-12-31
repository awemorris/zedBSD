// Prints a line of the test's output.
function show(name, value) { console.log('TT ' + name + ' = ' + value); }
function n(x) { return +x.toFixed(2); }
// The size of a grid and the places of its items inside its border box.
function grid(name, g) {
  g = g || document.getElementById(name);
  const o = g.getBoundingClientRect();
  const items = [...g.children].map(c => { const r = c.getBoundingClientRect(); return n(r.x - o.x) + ',' + n(r.y - o.y) + ' ' + n(r.width) + 'x' + n(r.height); });
  show(name, n(o.width) + 'x' + n(o.height) + ' [' + items.join('] [') + ']');
}
// Makes a grid with a style, and its items with theirs, prints it, and leaves it in the page.
function make(name, style, items, holder) {
  const box = document.createElement('div');
  box.style.cssText = holder || 'position:relative;width:500px;height:300px';
  const g = document.createElement('div');
  g.style.cssText = 'display:grid;' + style;
  for (const i of items) { const c = document.createElement('div'); c.style.cssText = i; g.append(c); }
  box.append(g); document.body.append(box);
  grid(name, g);
  return g;
}

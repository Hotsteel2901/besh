"""Smoke-test the export under its real base path, or a live Pages deployment."""
import os
import sys
from pathlib import Path
from playwright.sync_api import sync_playwright

url = sys.argv[1] if len(sys.argv) > 1 else 'http://127.0.0.1:8071/besh/'
screens = Path(os.environ.get('SHOTS', '/tmp'))
screens.mkdir(parents=True, exist_ok=True)
with sync_playwright() as pw:
    browser = pw.chromium.launch(executable_path=os.environ.get('CHROMIUM'))
    for width, height, locale in [(1440, 960, 'en-US'), (390, 844, 'zh-CN'), (768, 1024, 'en-US')]:
        page = browser.new_page(viewport=dict(width=width, height=height), locale=locale)
        errors = []
        page.on('pageerror', lambda e: errors.append(str(e)))
        page.on('console', lambda msg: errors.append(msg.text) if msg.type=='error' else None)
        page.on('response', lambda r: errors.append((r.status, r.url)) if r.status>=400 else None)
        page.goto(url, wait_until='networkidle')
        print(width, page.title(), errors, flush=True)
        page.screenshot(path=screens/f'besh-{width}.png')
        page.locator('.bar').get_by_text('WASM', exact=True).wait_for(timeout=6000)
        assert page.evaluate("document.documentElement.scrollWidth <= innerWidth")
        assert page.evaluate("Array.from(document.links).every(a=>!a.hash||!!document.getElementById(a.hash.slice(1)))")
        field=page.locator('#command')
        field.press('Enter')
        assert 'HELLO, BESH' in page.locator('.log').inner_text()
        field.fill('name=river\necho "$name" | upper > note\ncat note')
        field.press('Enter')
        assert 'RIVER' in page.locator('.log').inner_text()
        field.fill('pw')
        field.press('Tab')
        assert field.input_value()=='pwd'
        field.press('Enter')
        field.press('ArrowUp')
        assert field.input_value()=='pwd'
        page.locator('.tools button').last.click()
        page.locator('.tools button').first.click()
        page.reload(wait_until='networkidle')
        assert page.locator('.site.dark').count()==1
        assert page.locator('html').get_attribute('lang')==('en' if width==390 else 'zh-CN')
        page.locator('summary').first.click()
        assert page.locator('details[open]').count()==1
        assert not errors, errors
        page.close()
    browser.close()

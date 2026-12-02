"""Add the repository's comparison labels to lossless 8-bit PNG copies."""
import argparse
import os
from pathlib import Path
from PIL import Image, ImageChops, ImageDraw, ImageFont


def label_image(source, destination, label, corner):
    source, destination = Path(source), Path(destination)
    if source.resolve() == destination.resolve():
        raise ValueError('Preserve the original screenshot; choose a different output')
    header = source.read_bytes()[:25]
    if not header.startswith(b'\x89PNG\r\n\x1a\n') or header[24] != 8:
        raise ValueError('This labeling path preserves only 8-bit PNG inputs')
    with Image.open(source) as image:
        image.load()
        if image.mode not in ('RGB','RGBA'):
            raise ValueError(f'Unsupported screenshot mode: {image.mode}')
        original = image.copy()
        scale = image.height / 1440
        font = ImageFont.truetype(str(Path(os.environ.get('WINDIR','C:/Windows'))/'Fonts/arialbd.ttf'),round(64*scale))
        margin, outline = round(32*scale), max(1,round(4*scale))
        draw = ImageDraw.Draw(image)
        x = margin if corner == 'left' else round(image.width-margin-draw.textlength(label,font=font))
        y = margin
        box = draw.textbbox((x,y),label,font=font,anchor='lt',stroke_width=outline)
        draw.text((x,y),label,font=font,anchor='lt',fill='white',stroke_fill='black',stroke_width=outline)
        changed = ImageChops.difference(original,image).getbbox()
        assert changed and box[0] <= changed[0] and box[1] <= changed[1] and box[2] >= changed[2] and box[3] >= changed[3]
        destination.parent.mkdir(parents=True,exist_ok=True)
        options = {key:image.info[key] for key in ('icc_profile','dpi','exif') if key in image.info}
        image.save(destination,format='PNG',**options)
        with Image.open(destination) as saved:
            assert saved.size == original.size and ImageChops.difference(saved,image).getbbox() is None
        return {'file':str(destination),'label':label,'corner':corner,'size':image.size,'changed_bounds':changed}


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('source',type=Path)
    parser.add_argument('destination',type=Path)
    parser.add_argument('label')
    parser.add_argument('--corner',choices=['left','right'],required=True)
    args = parser.parse_args()
    print(label_image(args.source,args.destination,args.label,args.corner))

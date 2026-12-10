---
title: [{{version}}] Update the product image base pins to the {{snapshot_date}} snapshot
labels: 3 Build
---
The infrastructure pipeline found updates for the Ubuntu part of the product images (arangodb/core and arangodb/client-tools, without ArangoDB) and pinned them in VERSIONS. The nightly and release pipelines of `{{branch}}` build the images with these pins.

### Updated

{{changes}}

### Diff

```diff
{{diff}}
```

Pipeline: {{run_url}}

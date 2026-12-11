---
title: [{{version}}] Update the product image base pins to the {{snapshot_date}} snapshot
labels: 3 Build
---
The infrastructure pipeline found updates for the Ubuntu part of the product images (arangodb/core and arangodb/client-tools, without ArangoDB), pinned them in VERSIONS and recorded them in the CHANGELOG. The nightly and release pipelines of `{{branch}}` build the images with these pins.

### Why

{{why}}

### Updated

{{changes}}

### Changelogs

{{changelogs}}

### Diff

```diff
{{diff}}
```

### CI

{{ci}}
{{others}}
Pipeline: {{run_url}}

<!-- product-base-pins {{fingerprint}} -->

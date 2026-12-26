// Clay picks which settings to show by the watch's platform name, and predates
// the Round 2 (gabbro): unknown, it would lose its color pickers. Tell Clay it's
// a Time Round (chalk), the color round watch it does know.
module.exports = function (Clay) {
  var generateUrl = Clay.prototype.generateUrl;
  Clay.prototype.generateUrl = function () {
    var w = this.meta.activeWatchInfo;
    if (w && w.platform === 'gabbro') {
      this.meta.activeWatchInfo = {
        platform: 'chalk', model: w.model, language: w.language, firmware: w.firmware
      };
    }
    return generateUrl.call(this);
  };
};
